"""Optional workspace group hierarchy, privilege ceilings and custom roles."""
import json

if __package__:
    from .identity import require
else:
    from identity import require


class Access:
    def __init__(self, config, label):
        parents = json.loads(config.get("FLUX_GROUP_PARENTS", "{}"))
        self.limits = json.loads(config.get("FLUX_GROUP_LIMITS", "{}"))
        self.profiles = json.loads(config.get("FLUX_CUSTOM_ROLES", "{}"))
        for options in (parents, self.limits, self.profiles):
            require(isinstance(options, dict) and len(options)<=1000 and
                    all(label.fullmatch(k) and k.strip()==k for k in options), "Invalid access policy names.")
        require(all(isinstance(p,str) and label.fullmatch(p) and p.strip()==p for p in parents.values()),
                "Invalid parent group.")
        self.ancestors = {}
        for group in parents:
            lineage, node = {group}, group
            while node in parents:
                node = parents[node]
                require(node not in lineage and len(lineage)<16, "Group hierarchy has a cycle or exceeds 16 levels.")
                lineage.add(node)
            self.ancestors[group] = frozenset(lineage)
        for mask in self.limits.values():
            require(type(mask) is int and 0<=mask<=511, "Invalid group permission mask.")
        for name, profile in self.profiles.items():
            require(name.lower() not in ("member","viewer","guest","owner","admin") and isinstance(profile,dict)
                    and set(profile)=={"base","allow"} and profile["base"] in ("member","viewer")
                    and type(profile["allow"]) is int and 0<=profile["allow"]<=511,
                    "A custom role needs a member or viewer base and a permission mask.")

    def groups(self, member):
        return self.ancestors.get(member["team"], frozenset((member["team"],)))

    def apply(self, member, restricted):
        profile = self.profiles.get(member["role"])
        if profile:
            member["profile"], member["role"] = member["role"], profile["base"]
        mask = restricted if member["role"] in ("viewer", "guest") else 511
        if profile:
            mask &= profile["allow"]
        for group in self.groups(member):
            mask &= self.limits.get(group, 511)
        member["allow"] = mask

    def connected(self, a, b, routes):
        left, right = self.groups(a), self.groups(b)
        return (a["team"] in right or b["team"] in left or
                any((x in left and y in right) or (y in left and x in right) for x,y in routes))
