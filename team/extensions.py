"""Optional workspace features beyond desktop sessions and the support queue.

Each feature module may define any of the following. None of them import
service.py, so they can be tested with a Workspace from the outside.

    setup(db)                 Create or migrate tables. Runs on every start.
    configure(ws, config)     Read deployment settings from the environment
                              mapping. Keep state on ws under one attribute.
    ACTIONS = {name: fn}      Authenticated POST /v1/<name>. fn(ctx) -> dict.
                              Runs with the workspace lock held inside one
                              transaction, after membership and policy checks.
    LIMITS = {name: bytes}    Larger request bodies for specific actions.
    ROUTES = {(method, path): fn}
                              Routes without a workspace session, such as a
                              public form or a device credential. fn(ws, env)
                              -> (status, [(header, value)], bytes). Take the
                              lock yourself and keep network I/O outside it.
    ASSETS = {path: (file, mime)}
                              Static files served from the team folder.
    directory(ctx) -> dict    Extra fields for the directory response,
                              returned under features[<module name>].
    event(ws, kind, data)     Called inside the transaction that records a
                              workspace event, such as "ticket" or "share".
                              Only queue work here. Never perform network I/O.
    tick(ws)                  Background work every 30 seconds while the
                              service runs. Never hold ws.lock during network
                              I/O. Exceptions are reported and retried later.

An action that must contact another service returns a callable instead of a
dict. The workspace commits, releases its lock and then calls it without
arguments. It returns the response dict and takes the lock again itself if it
needs to record the outcome.

A route may return the body as bytes or as (iterable of bytes, length) to
stream a large file.

Events emitted by the core (data fields in brackets):
    ticket   [action, id, actor, author, assigned] for request, reply, take,
             assign, schedule, close and survey. reply adds message.
    member   [action, id, actor] for issued, update, rotate and revoke.
    share    [action, id, host, viewer] for approve and ended.
    device   [action, id, owner] for enrolled and forget.
"""
import json
import sys
import threading
import traceback

if __package__:
    from .identity import Error, require
else:
    from identity import Error, require


class Context:
    """One authenticated request. The workspace lock is held and a transaction is open.
    remote is the WSGI REMOTE_ADDR, which a trusted proxy must set correctly."""
    __slots__ = ("ws", "uid", "key", "me", "admin", "members", "rules", "now", "body", "remote")

    def __init__(self, ws, uid, key, me, admin, members, rules, now, body, remote=None):
        self.ws, self.uid, self.key, self.me, self.admin = ws, uid, key, me, admin
        self.members, self.rules, self.now, self.body, self.remote = members, rules, now, body, remote

    @property
    def db(self):
        return self.ws.db

    @property
    def owner(self):
        return self.me["role"] == "owner"

    @property
    def workspace_admin(self):
        """An owner or an administrator without a department scope.
        Use for settings and records that belong to the whole workspace."""
        return self.admin and not self.me.get("scope")

    def require_admin(self, workspace=False):
        require(self.workspace_admin if workspace else self.admin)

    def log(self, action, detail):
        self.ws.log(self.uid, action, detail)

    def visible(self, other):
        return other in self.members and self.ws.visible(self.me, self.members[other])

    def manages(self, other):
        """Whether the caller may administer another member and that member's
        records. Department administrators are limited to their groups."""
        return self.admin and other in self.members and self.ws.manages(self.me, self.members[other])

    def oversees(self, other):
        """Whether the caller may see another member's records as an administrator.
        Includes the caller and, for a department, every member in its groups."""
        return other == self.uid or (self.admin and other in self.members
                                     and self.ws.oversees(self.me, self.members[other]))


def respond(status, result, headers=()):
    body = json.dumps(result).encode()
    return status, [("Content-Type", "application/json"), *headers], body


def read_json(env, limit):
    length = env.get("CONTENT_LENGTH", "")
    require(length.isdigit() and len(length) < 9 and int(length) <= limit, "Request too large.", 413)
    require(env.get("CONTENT_TYPE", "").split(";")[0] == "application/json", "JSON required.", 415)
    data = json.loads(env["wsgi.input"].read(int(length)))
    require(isinstance(data, dict), "Expected an object.", 400)
    return data


class Registry:
    """Collects the hooks of the enabled feature modules."""

    def __init__(self, modules, builtin):
        self.modules = tuple(modules)
        self.actions, self.limits, self.routes, self.assets = {}, {}, {}, {}
        for module in self.modules:
            name = module.__name__.rsplit(".", 1)[-1]
            for action, handler in getattr(module, "ACTIONS", {}).items():
                if action in builtin or action in self.actions:
                    raise RuntimeError(f"Duplicate workspace action {action} in {name}.")
                self.actions[action] = handler
            for action, size in getattr(module, "LIMITS", {}).items():
                if action not in self.actions or not 4096 <= size <= 16 * 1024 * 1024:
                    raise RuntimeError(f"Invalid request limit for {action} in {name}.")
                self.limits[action] = size
            for route, handler in getattr(module, "ROUTES", {}).items():
                if route in self.routes:
                    raise RuntimeError(f"Duplicate route {route} in {name}.")
                self.routes[route] = handler
            self.assets.update(getattr(module, "ASSETS", {}))

    def setup(self, db):
        for module in self.modules:
            if hasattr(module, "setup"):
                module.setup(db)

    def configure(self, ws, config):
        for module in self.modules:
            if hasattr(module, "configure"):
                module.configure(ws, config)

    def emit(self, ws, kind, data):
        # Runs in the caller's transaction, so an error rolls back the change too.
        for module in self.modules:
            if hasattr(module, "event"):
                module.event(ws, kind, data)

    def directory(self, ctx):
        extra = {}
        for module in self.modules:
            if hasattr(module, "directory"):
                info = module.directory(ctx)
                if info:
                    extra[module.__name__.rsplit(".", 1)[-1]] = info
        return extra

    def tick(self, ws, only=None):
        for module in self.modules if only is None else (only,):
            if hasattr(module, "tick"):
                try:
                    module.tick(ws)
                except Exception:  # Keep other features running. Retry on the next tick.
                    print(f"Background task {module.__name__} failed:", file=sys.stderr)
                    traceback.print_exc(file=sys.stderr)


class Background(threading.Thread):
    """Runs every module's tick() until stopped. Optional for WSGI deployments.
    Each module ticks in its own thread, so a slow service holds up only its own feature."""

    def __init__(self, ws, interval=30):
        super().__init__(name="flux-background", daemon=True)
        self.ws, self.interval, self.halt = ws, interval, threading.Event()

    def run(self):
        running = {}
        while not self.halt.is_set():
            for module in self.ws.extensions.modules:
                # A tick that is still running is not started a second time.
                if hasattr(module, "tick") and not (module in running and running[module].is_alive()):
                    running[module] = threading.Thread(target=self.ws.extensions.tick, args=(self.ws, module),
                                                       name="flux-" + module.__name__.rsplit(".", 1)[-1], daemon=True)
                    running[module].start()
            self.halt.wait(self.interval)

    def stop(self):
        self.halt.set()


__all__ = ["Context", "Registry", "Background", "Error", "require", "respond", "read_json"]
