#include "mcptools.h"
#include "language.h"
#include "mcp.h"
#include "home.h"
#include "code.h"
#include "tabwindow.h"
#include "viewingsession.h"
#include "collaboration.h"
#include "participants.h"
#include "helpindex.h"
#include "team.h"
#include "managed.h"
#include "brandinfo.h"
#include "log.h"
#include "circle.h"
#include "errands.h"
#include "marks.h"
#include <QApplication>
#include <QBuffer>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QSysInfo>
#include <QTimer>

// Each tool does what a person would do here, with the same widgets, so that
// the window shows it and the app's own rules apply. Tools that wait poll the
// state every tenth of a second and never block the window.
namespace flux {
namespace {
const QStringList modeNames{"Motion","Studio","Lossless","Weave"};
const QStringList pageNames{"Connect","Share","Settings","Session","Library"};
QJsonObject field(const char *type,const QString &description) {return {{"type",type},{"description",description}};}
QJsonObject choice(const QStringList &values,const QString &description) {
    return {{"type","string"},{"enum",QJsonArray::fromStringList(values)},{"description",description}};
}
QJsonObject schema(const QJsonObject &properties,const QStringList &required={}) {
    QJsonObject result{{"type","object"},{"properties",properties}};
    if (!required.isEmpty()) result.insert("required",QJsonArray::fromStringList(required));
    return result;
}
// readOnly, destructive, idempotent and openWorld, as MCP's hints.
QJsonObject hints(bool readOnly,bool destructive,bool idempotent,bool openWorld) {
    QJsonObject result{{"readOnlyHint",readOnly},{"openWorldHint",openWorld}};
    if (!readOnly) {result.insert("destructiveHint",destructive);result.insert("idempotentHint",idempotent);}
    return result;
}
QJsonObject tool(const char *name,const QString &title,const QString &description,const QJsonObject &input,QJsonObject annotations) {
    annotations.insert("title",title);
    return {{"name",name},{"title",title},{"description",description},{"inputSchema",input},{"annotations",annotations}};
}
// Options that every tool on a remote session takes.
void sessionOptions(QJsonObject &properties,bool screenshot=true) {
    properties.insert("session",field("integer","Session number from get_status. Default: the session in front, or the only one."));
    properties.insert("display",QJsonObject{{"type","integer"},{"minimum",1},
                                            {"description","Display number in that session, as in get_status. Default: the one in front."}});
    if (screenshot) properties.insert("screenshot_after",field("boolean","Also return a screenshot taken a moment later."));
}
QString deviceId(const QByteArray &key) {return QString::fromLatin1(key.left(4).toHex().toUpper());}
QString deviceTitle(const Saved::Device &device) {
    return device.key.isEmpty()?device.name:device.name+"  ·  "+deviceId(device.key);
}
bool matches(const Saved::Device &device,const QString &wanted) {
    const auto text=wanted.trimmed();
    if (text.isEmpty()) return false;
    return !device.name.compare(text,Qt::CaseInsensitive) || (device.key.size()==32 && !deviceId(device.key).compare(text,Qt::CaseInsensitive)) ||
           (device.key.size()==32 && !Launch::savedId(device.key).compare(text,Qt::CaseInsensitive));
}
// The key and whether Shift goes with it, on a US keyboard.
bool usKey(char32_t c,int &code,bool &shift) {
    shift=false;
    if (c>='a' && c<='z') {code=Qt::Key_A+int(c-'a');return true;}
    if (c>='A' && c<='Z') {code=Qt::Key_A+int(c-'A');shift=true;return true;}
    if (c>='0' && c<='9') {code=Qt::Key_0+int(c-'0');return true;}
    static const QHash<char32_t,std::pair<int,bool>> table{
        {' ',{Qt::Key_Space,false}},{'-',{Qt::Key_Minus,false}},{'_',{Qt::Key_Minus,true}},{'=',{Qt::Key_Equal,false}},
        {'+',{Qt::Key_Equal,true}},{'[',{Qt::Key_BracketLeft,false}},{'{',{Qt::Key_BracketLeft,true}},{']',{Qt::Key_BracketRight,false}},
        {'}',{Qt::Key_BracketRight,true}},{'\\',{Qt::Key_Backslash,false}},{'|',{Qt::Key_Backslash,true}},{';',{Qt::Key_Semicolon,false}},
        {':',{Qt::Key_Semicolon,true}},{'\'',{Qt::Key_Apostrophe,false}},{'"',{Qt::Key_Apostrophe,true}},{',',{Qt::Key_Comma,false}},
        {'<',{Qt::Key_Comma,true}},{'.',{Qt::Key_Period,false}},{'>',{Qt::Key_Period,true}},{'/',{Qt::Key_Slash,false}},
        {'?',{Qt::Key_Slash,true}},{'`',{Qt::Key_QuoteLeft,false}},{'~',{Qt::Key_QuoteLeft,true}},{'!',{Qt::Key_1,true}},
        {'@',{Qt::Key_2,true}},{'#',{Qt::Key_3,true}},{'$',{Qt::Key_4,true}},{'%',{Qt::Key_5,true}},{'^',{Qt::Key_6,true}},
        {'&',{Qt::Key_7,true}},{'*',{Qt::Key_8,true}},{'(',{Qt::Key_9,true}},{')',{Qt::Key_0,true}}};
    const auto found=table.constFind(c);
    if (found==table.cend()) return false;
    code=found->first;shift=found->second;
    return true;
}
Input key(Action action,int code) {return {action,0,0,code};}
}

McpTools::McpTools(Home *home):home(home),errands(std::make_unique<Errands>()) {
    connect(errands.get(),&Errands::rested,this,&McpTools::jobsOver);
}
McpTools::~McpTools()=default;

QJsonObject McpTools::text(const QString &text,bool error) {
    QJsonObject result{{"content",QJsonArray{QJsonObject{{"type","text"},{"text",text}}}}};
    if (error) result.insert("isError",true);
    return result;
}
QJsonObject McpTools::image(const QString &caption,const QImage &picture,const QByteArray &format,int quality) {
    QByteArray bytes;
    QBuffer buffer(&bytes);buffer.open(QIODevice::WriteOnly);
    const bool png=format=="png";
    if (!picture.save(&buffer,png?"PNG":"JPEG",png?-1:qBound(10,quality,100)))
        return text("Could not encode the picture.",true);
    return {{"content",QJsonArray{QJsonObject{{"type","text"},{"text",caption}},
        QJsonObject{{"type","image"},{"data",QString::fromLatin1(bytes.toBase64())},{"mimeType",png?"image/png":"image/jpeg"}}}}};
}

QString McpTools::instructions() {
    const auto product=QCoreApplication::applicationName();
    return product+" is a remote desktop app. These tools operate it as its user would, on this computer. "
        "Start with get_status. To work on another computer: connect (a code, an invitation link or a recent computer), then screenshot, "
        "mouse, type_text and press_keys; mouse coordinates are pixels of the latest screenshot of that display. "
        "Computers that let this one use a terminal need no session: run_command runs commands there, copy_files moves files both ways, "
        "list_folder looks around, and ask_agent gives a task to Claude Code there; list_computers says which ones. Prefer these to the mouse. "
        "To let someone see this computer: share_screen returns a code to type and a private invitation link, wait_for viewer_request, then "
        "approve_connection, but only after the person you expect confirms the verification code. Codes and links grant access: "
        "give them only to the intended person. Everything else in "+product+", including Teams, history, recordings, chat, "
        "whiteboard and every dialog, is reachable with ui_snapshot and ui_act (refs like e12). The person here sees every step "
        "in the window and can turn AI agents off at any time.";
}

QJsonArray McpTools::definitions() {
    QJsonArray list;
    list.append(tool("get_status","FluxDesk status",
        "What FluxDesk is doing now: whether this computer is shared (invitation link, a viewer waiting for approval with its "
        "verification code, the active share), connections being made, open remote sessions with their displays and sizes, "
        "questions waiting for an answer, messages on screen, and saved computers. Call it first, and whenever unsure.",
        schema({}),hints(true,false,true,false)));
    list.append(tool("list_computers","Recent computers",
        "Computers this one connected to before. Those with saved access connect again without a new invitation. "
        "check_online asks each whether it can be reached now, which takes up to 8 seconds.",
        schema({{"check_online",field("boolean","Ask each saved computer whether it is online now.")}}),hints(true,false,true,true)));
    list.append(tool("connect","Connect to a computer",
        "Open another computer's screen in FluxDesk. Give the code or invitation link (flux://…) that Show code made on that "
        "computer, its address or name on this network, Tailscale or another VPN, or the name or ID of a recent computer with "
        "saved access. An address needs the permanent password set there. A code or link needs approval there: "
        "the result then shows a verification code for the person there to compare. Waits until connected, until approval is "
        "needed, or until it fails.",
        schema({{"invitation",field("string","The 12 digit code, an invitation link beginning with flux://, or an address such as 100.101.102.103 or office-pc")},
                {"password",field("string","The permanent password of the computer at that address")},
                {"authenticator_code",field("string","Six digits from the authenticator app, if that computer asks for them beside the password")},
                {"computer",field("string","Name or ID of a recent computer from list_computers")},
                {"wait_seconds",QJsonObject{{"type","integer"},{"minimum",0},{"maximum",longestWait},{"description","How long to wait. Default 30."}}}}),
        hints(false,false,false,true)));
    list.append(tool("share_screen","Share this computer",
        "Let someone see this computer: chooses displays and permissions, then returns a code and a private invitation link. "
        "Give them only to the intended person. They still need approval with approve_connection, unless their device is "
        "always allowed. View only unless control is true.",
        schema({{"displays",QJsonObject{{"type","array"},{"items",QJsonObject{{"type","integer"},{"minimum",1}}},
                    {"description","Display numbers to share, 1 being the primary. Default: the first display."}}},
                {"all_displays",field("boolean","Share every display.")},
                {"control",field("boolean","Allow the viewer's keyboard and mouse. Default false.")},
                {"audio",field("boolean","Share the sound of this computer.")},
                {"file_sharing",field("boolean","Let files and folders go both ways.")},
                {"gamepads",field("boolean","Let games here use the viewer's gamepads.")},
                {"privacy_mode",field("boolean","Let the viewer darken these displays and block input here. Needs control.")},
                {"usb_devices",field("boolean","Let the viewer lend USB devices, each approved here.")},
                {"camera_and_microphone",field("boolean","Let the viewer use their own camera and microphone in programs here. Needs control.")},
                {"connection",field("string","automatic (default), local for the same network only, internet, or a local IPv4 address")},
                {"wait_seconds",QJsonObject{{"type","integer"},{"minimum",0},{"maximum",longestWait},{"description","How long to wait for the link. Default 20."}}}}),
        hints(false,false,false,true)));
    list.append(tool("approve_connection","Approve or decline a viewer",
        "Answer the viewer who waits to see this computer. Allow only after the person you expect confirms the verification code "
        "that get_status shows. always_allow saves their device so that it connects again without asking.",
        schema({{"allow",field("boolean","true to allow, false to decline.")},
                {"always_allow",field("boolean","Remember this device. It may connect without asking from now on.")}},{"allow"}),
        hints(false,true,false,true)));
    list.append(tool("stop_sharing","Stop sharing this computer",
        "Withdraw the invitation, decline a waiting viewer, or end the share for every viewer.",
        schema({}),hints(false,true,true,false)));
    list.append(tool("disconnect","End a remote session",
        "End a session with another computer, which closes its windows, or cancel a connection still being made. Without "
        "session it ends the connection being made, or the only session.",
        schema({{"session",field("integer","Session number from get_status.")},{"all",field("boolean","End every session.")}}),
        hints(false,true,true,true)));
    QJsonObject shot{{"max_width",QJsonObject{{"type","integer"},{"minimum",200},{"maximum",3840},{"description","Default 1280."}}},
                     {"max_height",QJsonObject{{"type","integer"},{"minimum",200},{"maximum",2160},{"description","Default 800."}}},
                     {"format",choice({"jpeg","png"},"Default jpeg.")}};
    sessionOptions(shot,false);
    list.append(tool("screenshot","See a remote display",
        "A picture of a display of the other computer in an open session, scaled to fit max_width by max_height. Mouse "
        "coordinates for that display are pixels of the latest screenshot.",
        schema(shot),hints(true,false,true,true)));
    QJsonObject pointer{{"action",choice({"move","click","double_click","triple_click","right_click","middle_click","down","up","drag","scroll"},
                            "What to do. drag goes from x,y to to_x,to_y with the button held.")},
                        {"x",field("number","Pixels from the left of the latest screenshot of that display.")},
                        {"y",field("number","Pixels from the top of the latest screenshot of that display.")},
                        {"to_x",field("number","Where a drag ends.")},{"to_y",field("number","Where a drag ends.")},
                        {"button",choice({"left","right","middle","back","forward"},"For click, down and up. Default left.")},
                        {"scroll_down",field("integer","Wheel steps for scroll: positive scrolls down, negative up. Default 3.")},
                        {"hold_keys",field("string","Keys held during the action, such as shift, ctrl or ctrl+alt.")}};
    sessionOptions(pointer);
    list.append(tool("mouse","Use the remote mouse",
        "Move, click, double_click, right_click, drag or scroll on a display of the other computer. Needs keyboard and mouse "
        "permission from that computer.",
        schema(pointer,{"action","x","y"}),hints(false,true,false,true)));
    QJsonObject typing{{"text",field("string","What to type. New lines press Enter and tabs press Tab.")}};
    sessionOptions(typing);
    list.append(tool("type_text","Type on the remote computer",
        "Type text on the other computer of a session, into whatever has the focus there.",
        schema(typing,{"text"}),hints(false,true,false,true)));
    QJsonObject keys{{"keys",field("string","Keys or shortcuts, such as enter, ctrl+c, cmd+space, alt+tab, shift+tab, f5, "
                                                "ctrl+alt+delete. Several separated by spaces are pressed one after another.")},
                     {"repeat",QJsonObject{{"type","integer"},{"minimum",1},{"maximum",100},{"description","Press it all this many times."}}}};
    sessionOptions(keys);
    list.append(tool("press_keys","Press keys on the remote computer",
        "Press keys or shortcuts on the other computer of a session. ctrl is the Control key; cmd is Command on a Mac and the "
        "Windows key elsewhere; alt is Alt or Option.",
        schema(keys,{"keys"}),hints(false,true,false,true)));
    list.append(tool("send_files","Send files",
        "Send files or folders from this computer to the other computer of a session, or to the viewer of this computer's share. "
        "Needs File sharing in that session. They arrive in Downloads, FluxDesk there.",
        schema({{"paths",QJsonObject{{"type","array"},{"items",QJsonObject{{"type","string"}}},{"description","Absolute paths of files or folders here."}}},
                {"session",field("integer","Session number from get_status. Default: the session in front, or the viewer of this share.")}},{"paths"}),
        hints(false,false,false,true)));
    // On other computers without a window. They need no session.
    const auto computer=field("string","Full name or ID of a saved computer that lets this one use a terminal, as list_computers says. Default: the only one.");
    const auto waits=[](int usual){return QJsonObject{{"type","integer"},{"minimum",0},{"maximum",longestWait},
        {"description",QString("How long to wait for the end, %1 s by default. After that it goes on as a job with a number.").arg(usual)}};};
    const auto strings=[](const QString &what){return QJsonObject{{"type","array"},{"items",QJsonObject{{"type","string"}}},{"description",what}};};
    list.append(tool("run_command","Run a command on another computer",
        "Run a command on another computer of this person and get what it prints, its errors and its exit code. It needs no session and no window. "
        "It runs in the shell of the account there (on Windows cmd, where it is one line), in its home folder, without a terminal, so use commands that ask nothing.",
        schema({{"computer",computer},{"command",field("string","The command, as typed into a shell there.")},
                {"folder",field("string","Folder there to run it in. ~ is the home folder.")},
                {"input",field("string","Text the command reads from its standard input.")},{"wait_seconds",waits(30)}},{"command"}),
        hints(false,true,false,true)));
    list.append(tool("job","Follow or stop a job",
        "Wait for something that still runs on another computer and get what it printed since the last call, or stop it. Without a number: list all jobs.",
        schema({{"number",field("integer","The number of the job.")},{"wait_seconds",waits(30)},{"stop",field("boolean","End it.")}}),
        hints(false,true,true,true)));
    list.append(tool("copy_files","Copy files to or from another computer",
        "Copy files or folders between this computer and another one of this person, in either direction and to any folder. It needs no session.",
        schema({{"computer",computer},{"direction",choice({"to","from"},"to: from here to that computer. from: from there to here.")},
                {"paths",strings("Files or folders where they are now. Absolute paths; there, a path can also begin in the home folder.")},
                {"folder",field("string","Where they go. Default: Downloads there, or Downloads, FluxDesk here.")},
                {"existing",choice({"keep","replace","skip"},"What to do if a name is taken: keep both (default), replace it or skip it.")},{"wait_seconds",waits(longestWait)}},
               {"direction","paths"}),hints(false,true,false,true)));
    list.append(tool("list_folder","List a folder on another computer",
        "Names, sizes and times in a folder on another computer of this person. It needs no session.",
        schema({{"computer",computer},{"folder",field("string","Folder there. Default: the home folder.")}}),hints(true,false,true,true)));
    list.append(tool("ask_agent","Give a task to the agent on another computer",
        "Give a task to Claude Code on another computer of this person and get its answer. It knows that computer: its files, programs and projects. "
        "It has to be installed and signed in there. It works on its own without anyone to ask, so what it may do is what its settings there allow, "
        "and what you add here. Write the task so that it stands alone. Tasks often take minutes, so follow them with job.",
        schema({{"computer",computer},{"task",field("string","The task, with everything it needs to know.")},
                {"folder",field("string","Folder there to work in, such as a project. Default: the home folder.")},
                {"may_edit_files",field("boolean","Let it change files in that folder without asking.")},
                {"trust_folder",field("boolean","Use the folder's own CLAUDE.md, settings, hooks and MCP servers. They can run programs, so only for a project this person trusts.")},
                {"allowed_tools",strings("What else it may use without asking, in the words of Claude Code, such as \"Bash(git *)\" or \"WebFetch\".")},
                {"conversation",field("string","Go on with an earlier task: the conversation from its answer.")},{"wait_seconds",waits(longestWait)}},{"task"}),
        hints(false,true,false,true)));
    list.append(tool("clipboard","Read or write the clipboard",
        "This computer's clipboard. In a remote session FluxDesk keeps text in sync both ways: write here and paste there with "
        "ctrl+v or cmd+v, or copy there and read it here.",
        schema({{"action",choice({"read","write"},"read or write")},{"text",field("string","Text to write.")}},{"action"}),
        hints(false,false,true,false)));
    QJsonObject control{{"action",choice({"add_virtual_screen","remove_virtual_screen","privacy_on","privacy_off","full_screen","window",
                             "focus_display","tile_displays","as_tab","own_window","mute","unmute","set_resolution","ctrl_alt_delete","restart_computer",
                             "shut_down_computer","restart_safe_mode","open_tools","browse_files","bring_to_front"},"What to do.")},
                        {"value",field("string","For set_resolution: a size such as 1920x1080, match_window or restore.")}};
    sessionOptions(control,false);
    list.append(tool("session_control","Control a remote session",
        "Session features: add or remove a virtual screen, privacy mode (dark displays there), full screen, focus or tile "
        "displays, show a display as a tab of the window that sessions share or in a window of its own, sound, resolution of a display there, Ctrl+Alt+Delete, restart or shut down that computer, session tools "
        "(chat, whiteboard, files, recording) and shared files. The other computer may have to allow some.",
        schema(control,{"action"}),hints(false,true,false,true)));
    list.append(tool("settings","Read or change settings",
        "FluxDesk settings. Without values it only reads them. Keys: video_mode (Motion, Studio, Lossless, Weave), resolution "
        "(native, 2160p, 1440p, 1080p, 720p, 540p), frame_rate (30, 60, 90, 120), target_mbps (5 to 500), "
        "allow_internet_connections (true or false), open_sessions_on (automatic or a monitor number), lost_visits_continue "
        "(0, 60, 120 or 300 seconds), theme (light or dark).",
        schema({{"values",QJsonObject{{"type","object"},{"description","Settings to change, such as {\"video_mode\":\"Weave\",\"frame_rate\":60}."}}}}),
        hints(false,false,true,false)));
    list.append(tool("allowed_devices","Devices allowed to connect",
        "Devices that may connect to this computer without asking. list, remove one, or update what it may do without asking: "
        "file_sharing (can only be turned off), clipboard, display_changes, power_controls.",
        schema({{"action",choice({"list","remove","update"},"Default list.")},{"device",field("string","Name or ID from list.")},
                {"file_sharing",field("boolean","false turns saved file sharing off.")},
                {"clipboard",field("boolean","May share the clipboard.")},
                {"display_changes",field("boolean","May change resolutions here without asking.")},
                {"power_controls",field("boolean","May restart or shut down this computer without asking.")}}),
        hints(false,true,true,false)));
    list.append(tool("ui_snapshot","Read FluxDesk's windows",
        "Every visible FluxDesk window, dialog and open menu as text: headings, messages, buttons, switches, fields, lists and "
        "their state. Elements have refs like e12 for ui_act. Use it for anything the other tools do not cover.",
        schema({{"window",field("string","A window ref, main, or part of a window title. Default: all windows.")}}),
        hints(true,false,true,false)));
    list.append(tool("ui_act","Use FluxDesk's windows",
        "Act on an element from ui_snapshot by its ref: click, check, uncheck, set_text, select (an option, tab or list row by "
        "its text), double_click, key (such as enter, escape or ctrl+a), focus or close. steps runs several in order. "
        "Returns what changed on screen.",
        schema({{"ref",field("string","Element ref such as e12, or e12.3 for row 3 of a list.")},
                {"action",choice({"click","check","uncheck","set_text","select","double_click","key","focus","close"},"Default click.")},
                {"value",field("string","Text for set_text, the option for select, or keys for key.")},
                {"steps",QJsonObject{{"type","array"},{"description","Several actions in order, each with ref, action and value."},
                    {"items",QJsonObject{{"type","object"},{"properties",QJsonObject{{"ref",field("string","Element ref")},
                        {"action",field("string","As above")},{"value",field("string","As above")}}},{"required",QJsonArray{"ref"}}}}}}}),
        hints(false,true,false,false)));
    list.append(tool("ui_screenshot","Picture of a FluxDesk window",
        "A picture of a FluxDesk window: the main window, a dialog or a session window.",
        schema({{"window",field("string","A window ref, main, or part of a window title. Default: the window in front.")}}),
        hints(true,false,true,false)));
    list.append(tool("search_help","Search the FluxDesk guides",
        "Passages of the guides that come with FluxDesk, for how a feature works.",
        schema({{"query",field("string","What to look for.")}},{"query"}),hints(true,false,true,false)));
    list.append(tool("read_log","Read the FluxDesk log",
        "The latest lines of FluxDesk's diagnostic log, for why something failed. It holds no invitations, keys or typed text.",
        schema({{"lines",QJsonObject{{"type","integer"},{"minimum",1},{"maximum",500},{"description","Default 60."}}},
                {"contains",field("string","Only lines with this text.")}}),hints(true,false,true,false)));
    QJsonObject wait{{"event",choice({"viewer_request","invitation_ready","sharing","sharing_ended","connected","session_ended",
                          "idle","prompt","text","screen_change"},"What to wait for.")},
                     {"text",field("string","For text: words that should appear in a FluxDesk window.")},
                     {"seconds",QJsonObject{{"type","integer"},{"minimum",1},{"maximum",longestWait},{"description","Default 30."}}}};
    sessionOptions(wait,false);
    list.append(tool("wait_for","Wait for something",
        "Wait until a viewer asks to connect, the invitation is ready, sharing starts or ends, a connection opens, a session "
        "ends, FluxDesk is idle, a question appears, text appears in a window, or a remote display changes.",
        schema(wait,{"event"}),hints(true,false,true,true)));
    return list;
}
bool McpTools::exists(const QString &name) {
    static const auto names=[]{
        QSet<QString> set;
        for (const auto &item:definitions()) set.insert(item.toObject().value("name").toString());
        return set;
    }();
    return names.contains(name);
}

void McpTools::call(const QString &name,const QJsonObject &args,Reply reply) {
    // A tool that throws or misbehaves must still answer.
    auto once=std::make_shared<bool>(false);
    Reply answer=[once,reply](QJsonObject result){if (!std::exchange(*once,true)) reply(std::move(result));};
    static const QSet<QString> changes{"connect","share_screen","approve_connection","stop_sharing","disconnect","send_files",
                                       "session_control","allowed_devices","run_command","copy_files","ask_agent"};
    if (changes.contains(name)) qCInfo(lcApp).noquote()<<"An AI agent used"<<name;
    else qCDebug(lcApp).noquote()<<"An AI agent used"<<name;
    if (name=="get_status") return answer(status());
    if (name=="list_computers") {const auto now=computers(args,answer);if (!now.isEmpty()) answer(now);return;}
    if (name=="connect") return connectTo(args,answer);
    if (name=="share_screen") return share(args,answer);
    if (name=="approve_connection") return approve(args,answer);
    if (name=="stop_sharing") return stopSharing(answer);
    if (name=="disconnect") return disconnect(args,answer);
    if (name=="screenshot") {
        // A window behind another one gets no pictures. What it shows may be old.
        QString error;
        rested=false;
        session(args,error);
        if (rested) return poll(1200,[]{return false;},[this,args,answer](bool){answer(screenshot(args));});
        return answer(screenshot(args));
    }
    if (name=="mouse") return mouse(args,answer);
    if (name=="type_text") return typeText(args,answer);
    if (name=="press_keys") return pressKeys(args,answer);
    if (name=="send_files") return answer(sendFiles(args));
    if (name=="run_command") return runCommand(args,answer);
    if (name=="job") return jobs(args,answer);
    if (name=="copy_files") return copyFiles(args,answer);
    if (name=="list_folder") return listFolder(args,answer);
    if (name=="ask_agent") return askAgent(args,answer);
    if (name=="clipboard") return answer(clipboard(args));
    if (name=="session_control") return sessionControl(args,answer);
    if (name=="settings") return answer(settings(args));
    if (name=="allowed_devices") return answer(allowedDevices(args));
    if (name=="ui_snapshot") return answer(uiSnapshot(args));
    if (name=="ui_act") return uiAct(args,answer);
    if (name=="ui_screenshot") return answer(uiScreenshot(args));
    if (name=="search_help") return answer(helpSearch(args));
    if (name=="read_log") return answer(log(args));
    if (name=="wait_for") return waitFor(args,answer);
    answer(text("Unknown tool "+name,true));
}

void McpTools::poll(int timeoutMs,std::function<bool()> ready,std::function<void(bool)> done) {
    if (ready()) return done(true);
    if (timeoutMs<=0) return done(false);
    auto *timer=new QTimer(this);timer->setInterval(100);
    QElapsedTimer clock;clock.start();
    connect(timer,&QTimer::timeout,this,[timer,clock,timeoutMs,ready=std::move(ready),done=std::move(done)]{
        const bool met=ready();
        if (!met && clock.elapsed()<timeoutMs) return;
        timer->stop();timer->deleteLater();
        done(met);
    });
    timer->start();
}

// What the person here would read on the screen about sharing.
QString McpTools::shareSummary() const {
    auto *h=home;
    const auto left=h->countLabel->isVisible()?" ("+h->countLabel->text()+")":QString();
    if (h->sharing) {
        QString s="shared"+(h->countLabel->isVisible()?" for "+h->countLabel->text():QString())+". "+h->state->text()+".";
        if (!h->access->text().isEmpty()) s+=" Allowed: "+h->access->text().simplified()+".";
        if (h->viewersButton->isVisible()) s+=" "+h->viewersButton->text()+".";
        if (!h->alert->text().isEmpty()) s+=" "+h->alert->text();
        return s+" Use stop_sharing to end it.";
    }
    if (!h->link || !h->hosting) return "not shared.";
    if (h->allow->isVisible()) {
        QString s="a viewer is waiting for approval"+left+". "+h->detail->text();
        if (h->codeText->isVisible() && !h->codeText->text().isEmpty())
            s+=" Verification code here: "+h->codeText->text()+". Ask the viewer to read the code they see; approve only if it matches.";
        if (!h->alert->text().isEmpty()) s+=" "+h->alert->text();
        return s+" Answer with approve_connection.";
    }
    if (!h->invite->text().isEmpty())
        return "waiting for the viewer"+left+". "+(h->desk?"Code: "+Code::grouped(h->desk->code())+". ":QString())+
               "Invitation link: "+h->invite->text()+" "+h->access->text().simplified();
    return h->state->text()+". "+h->detail->text();
}
QString McpTools::connectionSummary() const {
    auto *h=home;
    if (h->comeback && !h->link) return "waiting for a computer to come back. "+h->state->text()+". "+h->detail->text();
    if ((!h->link && !h->search) || h->hosting) return {};
    QString s=h->state->text()+". "+h->detail->text();
    if (h->codeText->isVisible() && !h->codeText->text().isEmpty())
        s+=" Verification code: "+h->codeText->text()+". The person at the other computer should see the same code before they allow it.";
    if (h->countLabel->isVisible()) s+=" ("+h->countLabel->text()+")";
    return s;
}
QString McpTools::sessionLine(ViewingSession *s) const {
    QString computer;
    if (!s->computer.isEmpty()) for (const auto &device:Saved::devices(false)) if (device.key==s->computer) computer=device.name;
    QStringList shown;
    for (int i=0;i<s->views.size();++i) if (const auto v=s->views[i]) {
        const auto size=sourceSize(s,i);
        shown<<QString("display %1 = %2 %3×%4%5").arg(i+1).arg(s->config.displayName(i)).arg(size.width()).arg(size.height())
                   .arg(!v->isOpen()?" (hidden)":TabWindow::of(v)?v->isVisible()?" (tab in front)":" (tab)":
                        v->isFullScreen()?" (full screen)":v->isMinimized()?" (minimized)":"");
    }
    QStringList extras{s->canControl()?"keyboard and mouse":"view only"};
    if (!s->fileAction().isEmpty()) extras<<"file sharing";
    if (s->abilities&PrivacyMode) extras<<(s->privacy?"privacy mode on":"privacy mode available");
    if (s->ending()) extras<<"ending";
    return QString("Session %1%2 · %3 · %4 · %5").arg(s->number).arg(computer.isEmpty()?QString():" with "+computer)
        .arg(s->route,shown.join(", "),extras.join(" · "));
}
QJsonObject McpTools::status() {
    auto *h=home;
    QStringList out;
    const int page=h->pages->currentIndex();
    out<<QString("%1 %2 on %3. Main window %4.").arg(QCoreApplication::applicationName(),QCoreApplication::applicationVersion(),QSysInfo::prettyProductName(),
        !h->isVisible()?"hidden (it hides during remote sessions)":h->isMinimized()?"minimized":"open on the "+pageNames.value(page)+" page");
    if (h->team->signedIn())
        out<<"Signed in to the team workspace "+h->team->title()+" as "+h->team->role()+". Invitations arrive in its inbox: open it with ui_snapshot and ui_act.";
    else if (h->team->managed()) out<<"This computer requires a sign-in to its team workspace before sharing or connecting.";
    out<<"This computer: "+shareSummary();
    if (const auto pending=connectionSummary();!pending.isEmpty()) out<<"Connecting: "+pending;
    if (h->sessions.isEmpty()) out<<"Remote sessions: none.";
    else {
        out<<QString("Remote sessions (%1):").arg(h->sessions.size());
        for (auto *s:h->sessions) out<<"  "+sessionLine(s);
    }
    if (h->tools && h->sharing && !h->tools->queue.isEmpty()) out<<QString("Files waiting to send to the viewer: %1.").arg(h->tools->queue.size());
    for (auto *s:h->sessions) if (s->tools && (!s->tools->queue.isEmpty() || s->tools->transfer.busy()))
        out<<QString("Session %1 is transferring files%2.").arg(s->number).arg(s->tools->queue.isEmpty()?QString():QString(", %1 more waiting").arg(s->tools->queue.size()));
    if (const auto open=prompts();!open.isEmpty()) out<<"Waiting for an answer:\n"+open;
    if (h->notification->isVisible() && !h->notice->text().isEmpty()) out<<"Message: "+h->notice->text();
    if (h->error->isVisible() && !h->error->text().isEmpty()) out<<"Error on the Connect page: "+h->error->text();
    if (!h->team->signedIn() && !h->team->managed()) {
        const auto recent=Saved::devices(false),allowed=Saved::devices(true);
        QStringList names;
        for (const auto &device:recent) if (names.size()<8) names<<device.name;
        out<<QString("Recent computers: %1%2. Allowed devices: %3.").arg(recent.size())
             .arg(names.isEmpty()?QString():" ("+names.join(", ")+")").arg(allowed.size());
    }
    return text(out.join('\n'));
}

QJsonObject McpTools::computers(const QJsonObject &args,Reply reply) {
    auto *h=home;
    if (h->team->signedIn() || h->team->managed())
        return text("This computer uses a team workspace, which lists its computers in Teams. Use ui_snapshot and ui_act.",true);
    auto list=[this]{
        QStringList out;
        const auto devices=Saved::devices(false)+home->circle->elsewhere()+home->onTailscale+home->onNetwork;
        if (devices.isEmpty()) return text("No recent computers yet. Connect once with a code or an invitation link.");
        for (const auto &device:devices) {
            const bool stranger=(device.key.isEmpty() || !device.via.isEmpty()) && device.place.isEmpty();
            const auto words=Presence::labelOf(device,stranger?Presence::Removed:home->presenceOf(device)).text;
            const auto mark=Mark::of(device.key);
            out<<QString("%1 · ID %2 · %3%4%5%6%7").arg(Saved::nameOf(device),device.key.isEmpty()?QString("none"):deviceId(device.key),
                stranger?QString("needs a new invitation"):device.key.isEmpty() || !device.via.isEmpty()?"asks for its password, connect with invitation "+device.place:QString("saved access, connect by name"),
                words.isEmpty()?QString():" · "+words,mark.group.isEmpty()?QString():" · group "+mark.group,
                mark.tags.isEmpty()?QString():" · tags "+mark.tags.join(", "),mark.favorite?QString(" · favorite"):QString())+
                (device.terminal && device.shell.size()==32?" · run_command, copy_files and ask_agent work there without a session":"");
        }
        return text(out.join('\n'));
    };
    if (!args.value("check_online").toBool()) return list();
    auto devices=Saved::devices(false)+h->onTailscale+h->onNetwork;
    devices.removeIf([this](const Saved::Device &d){return (d.key.isEmpty() && d.place.isEmpty()) || home->presenceOf(d)==Presence::Connected;});
    if (devices.isEmpty() || h->busy()) return list();
    h->presence->check(devices,h->relayAccess());
    poll(8000,[this,devices]{
        return std::none_of(devices.begin(),devices.end(),[this](const Saved::Device &d){return home->presence->state(d)==Presence::Checking;});
    },[list,reply](bool){reply(list());});
    return {};
}

// An agent that uses a session looks at it as well, also behind other windows.
ViewingSession *McpTools::session(const QJsonObject &args,QString &error) const {
    auto *found=choose(args,error);
    if (found) for (auto *w:found->windows()) rested|=w->attend(60);
    return found;
}
ViewingSession *McpTools::choose(const QJsonObject &args,QString &error) const {
    const auto &list=home->sessions;
    if (list.isEmpty()) {error="No remote session is open. Use connect first.";return nullptr;}
    if (args.contains("session")) {
        const int wanted=args.value("session").toInt(-1);
        QStringList numbers;
        for (auto *s:list) {
            if (s->number==wanted && !s->ending()) return s;
            numbers<<QString::number(s->number);
        }
        error=QString("There is no session %1. Open sessions: %2.").arg(wanted).arg(numbers.join(", "));
        return nullptr;
    }
    for (auto *s:list) for (auto *w:s->windows()) if (w->inFront() && !s->ending()) return s;
    for (auto it=list.crbegin();it!=list.crend();++it) if (!(*it)->ending()) return *it;
    error="The only session is ending.";
    return nullptr;
}
Viewer *McpTools::display(ViewingSession *s,const QJsonObject &args,int &index,QString &error) const {
    if (args.contains("display")) {
        index=args.value("display").toInt()-1;
        if (const auto v=s->views.value(index)) return v.data();
        error=QString("Session %1 has no display %2.").arg(s->number).arg(index+1);
        return nullptr;
    }
    if (s->active && s->active->isOpen()) {index=s->active->displayIndex();return s->active.data();}
    for (int i=0;i<s->views.size();++i) if (s->views[i] && !s->views[i]->isHidden()) {index=i;return s->views[i].data();}
    for (int i=0;i<s->views.size();++i) if (s->views[i]) {index=i;return s->views[i].data();}
    error=QString("Session %1 shows no display.").arg(s->number);
    return nullptr;
}
QSize McpTools::sourceSize(ViewingSession *s,int index) const {
    return index>=0 && index<s->config.screens.size()?s->config.screens[index].pixels:QSize();
}
QSize McpTools::shotSize(ViewingSession *s,int index) const {
    for (const auto &shot:shots) if (shot.session==s && shot.index==index) return shot.size;
    // The size a screenshot has by default.
    auto size=sourceSize(s,index);
    if (size.width()>1280 || size.height()>800) size=size.scaled(1280,800,Qt::KeepAspectRatio);
    return size;
}
bool McpTools::place(ViewingSession *s,int index,double x,double y,quint16 &wx,quint16 &wy) const {
    const auto size=shotSize(s,index);
    if (size.isEmpty() || x<-0.5 || y<-0.5 || x>size.width()-0.5 || y>size.height()-0.5) return false;
    auto scale=[](double value,int extent){return quint16(qBound(0,qRound(value*65535.0/qMax(1,extent-1)),65535));};
    wx=scale(x,size.width());wy=scale(y,size.height());
    return true;
}
// Agents name keys as they mean them. A Mac takes Command where others take Control.
int McpTools::mapKey(ViewingSession *s,int code) const {
    if (s->config.keyboardHost!=KeyboardHost::Apple) return code;
    if (code==Qt::Key_Control) return Qt::Key_Meta;
    if (code==Qt::Key_Meta) return Qt::Key_Control;
    return code;
}
QList<int> McpTools::modifiers(ViewingSession *s,const QString &text,QString &error) const {
    if (text.trimmed().isEmpty()) return {};
    QString unknown;
    auto codes=combination(text,&unknown);
    if (codes.isEmpty()) {error="Unknown key in hold_keys: "+unknown;return {};}
    for (auto &code:codes) code=mapKey(s,code);
    return codes;
}
// Straight to that display of the session, as its window would send it. A
// hidden window of a focused layout still gets its own input.
void McpTools::send(ViewingSession *s,int index,const QList<Input> &events,int spacingMs,std::function<void()> done) {
    auto deliver=[guard=QPointer(s),index](const Input &event){
        if (!guard || !guard->canControl()) return;
        auto *transport=guard->transport;
        QMetaObject::invokeMethod(transport,[transport,index,event]{transport->input(index,event);});
    };
    if (!spacingMs) {
        for (const auto &event:events) deliver(event);
        return done();
    }
    // Spread out, so that programs there see a movement and not a jump.
    auto queue=std::make_shared<QList<Input>>(events);
    auto *timer=new QTimer(this);timer->setInterval(spacingMs);
    connect(timer,&QTimer::timeout,this,[timer,queue,deliver,done]{
        if (queue->isEmpty()) {timer->stop();timer->deleteLater();return done();}
        deliver(queue->takeFirst());
    });
    timer->start();
}
void McpTools::settle(const QJsonObject &args,ViewingSession *s,int index,const QString &said,Reply reply) {
    if (!args.value("screenshot_after").toBool()) return reply(text(said));
    QTimer::singleShot(700,this,[this,args,guard=QPointer(s),index,said,reply]{
        if (!guard) return reply(text(said+" The session has ended since."));
        auto options=args;
        options.insert("session",guard->number);options.insert("display",index+1);
        auto result=screenshot(options);
        auto content=result.value("content").toArray();
        if (!content.isEmpty()) content[0]=QJsonObject{{"type","text"},{"text",said+"\n"+content[0].toObject().value("text").toString()}};
        result.insert("content",content);
        reply(result);
    });
}

// Which relays to use is the person's choice.
static constexpr char relaysFirst[]="FluxDesk asks how computers should find each other over the internet. The person here has to choose relays first, in the window that is open now or under Settings, Connection.";
void McpTools::connectTo(const QJsonObject &args,Reply reply) {
    auto *h=home;
    const auto invitation=args.value("invitation").toString().trimmed();
    const auto name=args.value("computer").toString().trimmed();
    if (invitation.isEmpty()==name.isEmpty()) return reply(text("Give either invitation or computer.",true));
    if (h->team->signedIn() || h->team->managed())
        return reply(text("This computer uses a team workspace: invitations arrive in its inbox. Open Teams with ui_snapshot and ui_act.",true));
    if (h->busy()) return reply(text("FluxDesk is busy. This computer: "+shareSummary()+" "+connectionSummary()+" Finish or stop that first.",true));
    sessionsBefore=h->sessionCounter;
    h->showPage(0);
    if (!invitation.isEmpty()) {
        h->field->setText(invitation);
        h->givenPassword=args.value("password").toString();h->givenCode=args.value("authenticator_code").toString().remove(' ');
        h->join();
        if (h->relayQuestion) return reply(text(relaysFirst,true));
        if (!h->link && !h->search && !h->knock) return reply(text(h->error->text().isEmpty()?"The code or link was not accepted.":h->error->text(),true));
    } else {
        const auto devices=Saved::devices(false)+h->circle->elsewhere()+h->onTailscale+h->onNetwork;
        const Saved::Device *found=nullptr;
        for (const auto &device:devices) if (matches(device,name)) {found=&device;break;}
        if (!found) for (const auto &device:devices) if (Saved::nameOf(device).contains(name,Qt::CaseInsensitive) || device.name.contains(name,Qt::CaseInsensitive)) {found=&device;break;}
        QStringList names;
        for (const auto &device:devices) names<<Saved::nameOf(device);
        if (!found) return reply(text("No recent computer is called "+name+(names.isEmpty()?QString(". There are none yet."):". Recent: "+names.join(", ")),true));
        if ((found->key.size()!=32 || !found->via.isEmpty()) && found->place.isEmpty()) return reply(text(found->name+" needs a new code from that computer.",true));
        h->givenPassword=args.value("password").toString();h->givenCode=args.value("authenticator_code").toString().remove(' ');
        h->openComputer(*found);
        if (h->relayQuestion) return reply(text(relaysFirst,true));
        if (!h->link && !h->knock) return reply(text(h->notice->text().isEmpty()?"Could not start connecting to "+found->name+".":h->notice->text(),true));
    }
    const int seconds=qBound(0,args.value("wait_seconds").toInt(30),longestWait);
    const int counter=sessionsBefore;
    auto fresh=[this,counter]()->ViewingSession *{
        for (auto *s:home->sessions) if (s->number>counter && !s->ending()) return s;
        return nullptr;
    };
    poll(seconds*1000,[this,fresh]{
        return fresh() || (!home->link && !home->search && !home->knock) || home->passwordDialog || home->hosting || (home->codeText->isVisible() && !home->codeText->text().isEmpty()) ||
               home->moment==Home::Stage::Comparing;
    },[this,fresh,reply](bool){
        if (auto *s=fresh()) return reply(text("Connected. "+sessionLine(s)+"\nUse screenshot to see it."));
        if (home->passwordDialog) return reply(text("That computer asks for its permanent password, and FluxDesk shows the question. Ask the "
                                                    "person for it and call connect again with password, after disconnect.",true));
        if (!home->link && !home->search && !home->knock) {
            const auto why=home->notice->text().isEmpty()?home->error->text():home->notice->text();
            return reply(text("Not connected. "+(why.isEmpty()?QString("The connection ended."):why),true));
        }
        if (home->codeText->isVisible() || home->moment==Home::Stage::Comparing)
            return reply(text("Waiting for the other computer to allow this connection. "+connectionSummary()+
                              "\nCall wait_for with event connected."));
        reply(text("Still connecting. "+connectionSummary()+" Call wait_for with event connected, or disconnect to stop."));
    });
}

void McpTools::share(const QJsonObject &args,Reply reply) {
    auto *h=home;
    if (h->busy()) return reply(text("FluxDesk is busy. This computer: "+shareSummary()+" "+connectionSummary(),true));
    if (!h->sessions.isEmpty()) return reply(text("Disconnect from remote computers before sharing this one.",true));
    if (h->team->signedIn())
        return reply(text("In a team workspace you share with a member: open Teams, Members with ui_snapshot and ui_act, choose them, then share_screen.",true));
    if (h->team->managed()) return reply(text("This computer requires a team sign-in before sharing.",true));
    h->showPage(1);
    if (h->pages->currentIndex()!=1) return reply(text("The Share page can't open now.",true));
    // An agent gets exactly what it asks for, whatever the person here prefers.
    h->setLevel(false);
    QStringList notes;
    QList<int> wanted;
    if (args.value("all_displays").toBool()) for (int i=0;i<h->choices.size();++i) wanted<<i;
    for (const auto &value:args.value("displays").toArray()) wanted<<value.toInt()-1;
    if (!wanted.isEmpty()) {
        for (int i:wanted) if (i<0 || i>=h->choices.size())
            return reply(text(QString("There is no display %1 here. This computer has %2.").arg(i+1).arg(h->choices.size()),true));
        for (int i=0;i<h->choices.size();++i) h->choices[i]->setChecked(wanted.contains(i) && supported(h->monitors[i].pixels));
    }
    auto set=[&](QAbstractButton *box,const char *key,const QString &what){
        if (!args.contains(key)) return;
        const bool on=args.value(key).toBool();
        if (on && (!box->isEnabled() || box->isHidden())) {notes<<what+" is not available here."+(box->toolTip().isEmpty()?QString():" "+box->toolTip());return;}
        box->setChecked(on);
    };
    set(h->control,"control","Keyboard and mouse");
    set(h->sound,"audio","System audio");
    set(h->fileSharing,"file_sharing","File sharing");
    h->updateMorePermissions();
    auto allow=[&](QAction *item,const char *key,const QString &what){
        if (!args.contains(key)) return;
        const bool on=args.value(key).toBool();
        if (on && !item->isEnabled()) {notes<<what+" is not available here. "+item->toolTip();return;}
        // Privacy mode can ask to set itself up, as it does for the person here.
        if (on && !item->isChecked()) item->trigger();
        else item->setChecked(on);
    };
    allow(h->allowGamepads,"gamepads","Gamepads");
    allow(h->allowPrivacy,"privacy_mode","Privacy mode");
    allow(h->allowUsb,"usb_devices","USB devices");
    allow(h->allowLend,"camera_and_microphone","The viewer's camera and microphone");
    if (const auto connection=args.value("connection").toString().trimmed().toLower();!connection.isEmpty()) {
        const auto data=connection=="automatic"?QString("auto"):connection;
        const int index=h->addresses->findData(data);
        if (index<0) {
            QStringList options;
            for (int i=0;i<h->addresses->count();++i) if (!h->addresses->itemData(i).toString().isEmpty())
                options<<(h->addresses->itemData(i).toString()=="auto"?QString("automatic"):h->addresses->itemData(i).toString());
            return reply(text("Unknown connection "+connection+". Choose one of: "+options.join(", "),true));
        }
        h->addresses->setCurrentIndex(index);
    }
    h->updateSelection();
    if (!h->share->isEnabled())
        return reply(text("Can't create an invitation: "+h->selected->text()+". "+h->networkHint->text(),true));
    h->share->click();
    if (h->relayQuestion) return reply(text(relaysFirst,true));
    if (!h->link) return reply(text(h->notice->text().isEmpty()?"Sharing did not start.":h->notice->text(),true));
    const int seconds=qBound(0,args.value("wait_seconds").toInt(20),longestWait);
    poll(seconds*1000,[h]{return !h->link || !h->invite->text().isEmpty() || h->allow->isVisible() || h->sharing;},
         [this,h,reply,notes](bool){
        const auto extra=notes.isEmpty()?QString():"\nNote: "+notes.join(" ");
        if (!h->link && !h->sharing)
            return reply(text("Sharing did not start. "+(h->notice->text().isEmpty()?h->state->text():h->notice->text())+extra,true));
        if (!h->invite->text().isEmpty())
            return reply(text((h->desk?"Code: "+Code::grouped(h->desk->code())+", to type on the other computer.\n":QString())+
                "Invitation link: "+h->invite->text()+"\n"+h->state->text()+". "+h->detail->text()+" It expires in "+
                h->countLabel->text().remove(" left")+". Shared: "+h->access->text().simplified()+
                "\nGive the code or the link only to the intended viewer. When they connect, call wait_for with event viewer_request, then "
                "approve_connection after they confirm the verification code."+extra));
        reply(text("This computer: "+shareSummary()+extra));
    });
}

void McpTools::approve(const QJsonObject &args,Reply reply) {
    auto *h=home;
    if (!h->link || !h->hosting || h->allow->isHidden()) return reply(text("No viewer is waiting for approval. This computer: "+shareSummary(),true));
    if (!args.contains("allow")) return reply(text("Say allow true or false.",true));
    if (!args.value("allow").toBool()) {
        h->cancel->click();
        return poll(5000,[h]{return !h->link;},[reply](bool){reply(text("Declined. The invitation is withdrawn."));});
    }
    if (!h->allow->isEnabled()) return reply(text("Approval is not possible now: "+h->state->text()+". "+h->detail->text(),true));
    QString note;
    if (args.value("always_allow").toBool()) {
        if (h->alwaysAllow->isVisible() && h->alwaysAllow->isEnabled()) h->alwaysAllow->setChecked(true);
        else note=" This device can't be always allowed. "+h->alert->text();
    }
    h->allow->click();
    poll(15000,[h]{return h->sharing || !h->link;},[this,h,reply,note](bool){
        if (h->sharing) return reply(text("Allowed. This computer is "+shareSummary()+note));
        if (!h->link) return reply(text("The viewer is gone. "+h->notice->text(),true));
        reply(text("Allowed. The session is starting: "+h->state->text()+"."+note));
    });
}

void McpTools::stopSharing(Reply reply) {
    auto *h=home;
    if (!(h->link && h->hosting) && !h->sharing) return reply(text("This computer is not shared."));
    h->end();
    poll(8000,[h]{return !h->link && !h->sharing;},[reply](bool done){
        reply(text(done?"This computer is no longer shared.":"Sharing is ending."));
    });
}

void McpTools::disconnect(const QJsonObject &args,Reply reply) {
    auto *h=home;
    QList<QPointer<ViewingSession>> ending;
    if (args.value("all").toBool()) {
        for (auto *s:h->sessions) ending<<s;
        if (h->search || (h->link && !h->hosting)) h->end();
        if (h->comeback && !h->link) h->stopWaiting();
    } else if (args.contains("session")) {
        QString error;
        auto *s=session(args,error);
        if (!s) return reply(text(error,true));
        ending<<s;
    } else if (h->search || (h->link && !h->hosting)) {
        h->end();
        return poll(8000,[h]{return !h->link && !h->search;},[reply](bool){reply(text("The connection was cancelled."));});
    } else if (h->comeback) {
        h->stopWaiting();
        return reply(text("Stopped waiting for the computer to come back."));
    } else if (h->sessions.size()==1) ending<<h->sessions.first();
    else if (h->sessions.isEmpty()) return reply(text("No session is open."));
    else return reply(text("Several sessions are open. Name one with session, or use all.",true));
    for (auto &s:ending) if (s) s->end();
    poll(10000,[ending]{return std::all_of(ending.begin(),ending.end(),[](const QPointer<ViewingSession> &s){return !s;});},
         [reply,count=ending.size()](bool done){
        reply(text(done?QString("Ended %1 session%2.").arg(count).arg(count==1?"":"s"):QString("The session is ending.")));
    });
}

QJsonObject McpTools::screenshot(const QJsonObject &args) {
    QString error;
    auto *s=session(args,error);
    if (!s) return text(error,true);
    int index=0;
    if (!display(s,args,index,error)) return text(error,true);
    const auto frame=s->pictures[size_t(index)].image();
    if (frame.isNull())
        return text(QString("Display %1 of session %2 has not shown a picture yet. Try again in a moment.").arg(index+1).arg(s->number),true);
    const int width=qBound(200,args.value("max_width").toInt(1280),3840),height=qBound(200,args.value("max_height").toInt(800),2160);
    auto size=frame.size();
    if (size.width()>width || size.height()>height) size=size.scaled(width,height,Qt::KeepAspectRatio);
    const auto picture=size==frame.size()?frame:frame.scaled(size,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
    shots.removeIf([s,index](const Shot &shot){return !shot.session || (shot.session==s && shot.index==index);});
    shots.append({s,index,picture.size()});
    const auto format=args.value("format").toString()=="png"?QByteArray("png"):QByteArray("jpeg");
    return image(QString("Session %1, display %2 (%3 × %4 there), as %5 × %6 pixels. Mouse x and y for this display are pixels of this picture.")
        .arg(s->number).arg(index+1).arg(frame.width()).arg(frame.height()).arg(picture.width()).arg(picture.height()),picture,format,85);
}

void McpTools::mouse(const QJsonObject &args,Reply reply) {
    QString error;
    auto *s=session(args,error);
    if (!s) return reply(text(error,true));
    int index=0;
    if (!display(s,args,index,error)) return reply(text(error,true));
    if (!s->canControl()) return reply(text(QString("Session %1 is view only: the other computer did not allow keyboard and mouse.").arg(s->number),true));
    const auto action=args.value("action").toString();
    if (!args.value("x").isDouble() || !args.value("y").isDouble()) return reply(text("Give x and y as numbers.",true));
    quint16 x=0,y=0;
    const auto size=shotSize(s,index);
    if (!place(s,index,args.value("x").toDouble(),args.value("y").toDouble(),x,y))
        return reply(text(QString("x and y must be inside the latest screenshot of display %1, which is %2 × %3 pixels.")
            .arg(index+1).arg(size.width()).arg(size.height()),true));
    static const QHash<QString,int> buttons{{"left",1},{"right",2},{"middle",3},{"back",4},{"forward",5}};
    int button=buttons.value(args.value("button").toString("left").toLower(),0);
    if (!button) return reply(text("button is left, right, middle, back or forward.",true));
    if (action=="right_click") button=2;
    if (action=="middle_click") button=3;
    if (button>3 && !(s->abilities&FreePointer)) return reply(text("The other computer takes only left, right and middle buttons.",true));
    const auto held=modifiers(s,args.value("hold_keys").toString(),error);
    if (!error.isEmpty()) return reply(text(error,true));
    QList<Input> events;
    for (int code:held) events<<key(Action::KeyDown,code);
    auto at=[&](Action what,quint16 px,quint16 py,int code=0){events<<Input{what,px,py,code};};
    int spacing=0;
    QString said;
    if (action=="move") {at(Action::Move,x,y);said="Moved the pointer.";}
    else if (action=="click" || action=="right_click" || action=="middle_click" || action=="double_click" || action=="triple_click") {
        at(Action::Move,x,y);
        const int times=action=="double_click"?2:action=="triple_click"?3:1;
        for (int i=0;i<times;++i) {at(Action::Down,x,y,button);at(Action::Up,x,y,button);}
        static const QHash<QString,QString> words{{"click","Clicked."},{"right_click","Right-clicked."},{"middle_click","Middle-clicked."},
                                                  {"double_click","Double-clicked."},{"triple_click","Triple-clicked."}};
        said=words.value(action);
    } else if (action=="down") {at(Action::Move,x,y);at(Action::Down,x,y,button);said="Pressed the button. Release it with up.";}
    else if (action=="up") {at(Action::Move,x,y);at(Action::Up,x,y,button);said="Released the button.";}
    else if (action=="drag") {
        quint16 tx=0,ty=0;
        if (!args.value("to_x").isDouble() || !args.value("to_y").isDouble() ||
            !place(s,index,args.value("to_x").toDouble(),args.value("to_y").toDouble(),tx,ty))
            return reply(text(QString("drag needs to_x and to_y inside the latest screenshot, %1 × %2 pixels.").arg(size.width()).arg(size.height()),true));
        at(Action::Move,x,y);at(Action::Down,x,y,button);
        for (int step=1;step<=12;++step)
            at(Action::Move,quint16(x+(int(tx)-int(x))*step/12),quint16(y+(int(ty)-int(y))*step/12));
        at(Action::Up,tx,ty,button);
        spacing=16;said="Dragged.";
    } else if (action=="scroll") {
        int steps=args.value("scroll_down").toInt(3);
        if (!steps) steps=3;
        at(Action::Move,x,y);
        for (int i=0;i<qMin(qAbs(steps),50);++i) at(Action::Scroll,x,y,steps>0?-120:120);
        spacing=12;said=QString("Scrolled %1 %2 steps.").arg(steps>0?"down":"up").arg(qAbs(steps));
    } else return reply(text("Unknown action "+action+".",true));
    for (auto it=held.crbegin();it!=held.crend();++it) events<<key(Action::KeyUp,*it);
    send(s,index,events,spacing,[this,args,guard=QPointer(s),index,said,reply]{
        if (!guard) return reply(text("The session ended.",true));
        settle(args,guard,index,said,reply);
    });
}

void McpTools::typeText(const QJsonObject &args,Reply reply) {
    QString error;
    auto *s=session(args,error);
    if (!s) return reply(text(error,true));
    int index=0;
    if (!display(s,args,index,error)) return reply(text(error,true));
    if (!s->canControl()) return reply(text(QString("Session %1 is view only.").arg(s->number),true));
    const auto value=args.value("text").toString();
    if (value.isEmpty()) return reply(text("Give the text to type.",true));
    if (value.size()>20000) return reply(text("That is too long for one call. Type it in parts of up to 20,000 characters.",true));
    const bool unicode=s->acceptsText();
    QList<Input> events;
    int skipped=0;
    auto press=[&](int code,bool shift=false){
        if (shift) events<<key(Action::KeyDown,Qt::Key_Shift);
        events<<key(Action::KeyDown,code)<<key(Action::KeyUp,code);
        if (shift) events<<key(Action::KeyUp,Qt::Key_Shift);
    };
    for (const char32_t c:value.toUcs4()) {
        if (c=='\r') continue;
        if (c=='\n') {press(Qt::Key_Return);continue;}
        if (c=='\t') {press(Qt::Key_Tab);continue;}
        if (unicode && textScalar(qint32(c))) {events<<Input{Action::Text,0,0,qint32(c)};continue;}
        int code=0;bool shift=false;
        if (usKey(c,code,shift)) press(code,shift);
        else ++skipped;
    }
    // A Linux desktop with X11 types what its keyboard lacks on spare keys, some thirty each second, and
    // leaves out the rest. Versions before 1.0.2 do that with every character.
    const bool all=!(s->abilities&Introduces);
    const auto rare=s->config.keyboardHost!=KeyboardHost::X11?0:
        std::count_if(events.begin(),events.end(),[all](const Input &e){return e.action==Action::Text && (all || e.code>126);});
    if (rare>1000) return reply(text("The other computer types such text slowly. Type it in parts of up to 1,000 characters, or write it to the clipboard and paste it there.",true));
    send(s,index,events,rare>20?40:0,[this,args,guard=QPointer(s),index,skipped,unicode,reply]{
        if (!guard) return reply(text("The session ended.",true));
        QString said="Typed.";
        if (skipped) said+=QString(" %1 character%2 could not be typed: the other computer takes only the keys of a US keyboard.")
                           .arg(skipped).arg(skipped==1?"":"s");
        else if (!unicode) said+=" The other computer takes keys, so they were typed as on a US keyboard.";
        settle(args,guard,index,said,reply);
    });
}

void McpTools::pressKeys(const QJsonObject &args,Reply reply) {
    QString error;
    auto *s=session(args,error);
    if (!s) return reply(text(error,true));
    int index=0;
    if (!display(s,args,index,error)) return reply(text(error,true));
    if (!s->canControl()) return reply(text(QString("Session %1 is view only.").arg(s->number),true));
    const auto keys=args.value("keys").toString().simplified();
    if (keys.isEmpty()) return reply(text("Give keys, such as enter or ctrl+c.",true));
    const int repeat=qBound(1,args.value("repeat").toInt(1),100);
    QList<Input> events;
    for (int round=0;round<repeat;++round) for (const auto &part:keys.split(' ',Qt::SkipEmptyParts)) {
        const auto lower=part.toLower();
        if (lower=="ctrl+alt+delete" || lower=="ctrl+alt+del") {
            // Windows answers this combination only when asked through its own channel.
            if (!s->config.securityKeys)
                return reply(text("This computer can't receive Ctrl+Alt+Delete. Windows takes it only at its sign-in screen through FluxDesk's service.",true));
            events<<Input{Action::WindowsSecurity};
            continue;
        }
        QString unknown;
        auto codes=combination(part,&unknown);
        if (codes.isEmpty()) return reply(text("Unknown key "+unknown+". Use names such as enter, tab, esc, backspace, delete, up, "
                                               "pagedown, home, f5, a, 1, comma, space, ctrl, shift, alt and cmd.",true));
        for (auto &code:codes) code=mapKey(s,code);
        for (int code:codes) events<<key(Action::KeyDown,code);
        for (auto it=codes.crbegin();it!=codes.crend();++it) events<<key(Action::KeyUp,*it);
    }
    send(s,index,events,0,[this,args,guard=QPointer(s),index,keys,reply]{
        if (!guard) return reply(text("The session ended.",true));
        settle(args,guard,index,"Pressed "+keys+".",reply);
    });
}

QJsonObject McpTools::sendFiles(const QJsonObject &args) {
    auto *h=home;
    QStringList paths;
    for (const auto &value:args.value("paths").toArray()) {
        auto path=value.toString().trimmed();
        if (path.startsWith("~/") || path=="~") path=QDir::homePath()+path.mid(1);
        const QFileInfo info(QDir::fromNativeSeparators(path));
        if (path.isEmpty() || !info.isAbsolute()) return text("Give absolute paths. Not usable: "+value.toString(),true);
        if (!info.exists()) return text("Not found: "+QDir::toNativeSeparators(info.filePath()),true);
        paths<<info.absoluteFilePath();
    }
    if (paths.isEmpty()) return text("Give at least one path.",true);
    Collaboration *tools=nullptr;
    QString where;
    if (!args.contains("session") && h->sessions.isEmpty() && h->sharing && h->tools) {tools=h->tools.get();where="the viewer";}
    else {
        QString error;
        auto *s=session(args,error);
        if (!s) return text(error,true);
        tools=s->tools.get();where=QString("session %1").arg(s->number);
    }
    if (!tools || !(tools->flags&Files))
        return text("File sharing is off in "+where+". The computer that shares turns on File sharing before it invites.",true);
    tools->sendPaths(paths);
    return text(QString("Sending %1 item%2 to %3, one after another. They arrive in Downloads, FluxDesk there. "
                        "get_status shows while files are still on their way.").arg(paths.size()).arg(paths.size()==1?"":"s").arg(where));
}

QJsonObject McpTools::clipboard(const QJsonObject &args) {
    auto *board=QGuiApplication::clipboard();
    const auto action=args.value("action").toString();
    if (action=="read") {
        const auto value=board->text();
        return text(value.isEmpty()?QString("The clipboard holds no text."):value);
    }
    if (action=="write") {
        if (!args.value("text").isString()) return text("Give the text to write.",true);
        board->setText(args.value("text").toString());
        return text(home->sessions.isEmpty()?QString("Written to the clipboard.")
            :QString("Written to the clipboard. Open sessions receive it shortly; paste it there with ctrl+v or cmd+v."));
    }
    return text("action is read or write.",true);
}

void McpTools::sessionControl(const QJsonObject &args,Reply reply) {
    QString error;
    auto *s=session(args,error);
    if (!s) return reply(text(error,true));
    int index=0;
    auto *v=display(s,args,index,error);
    if (!v) return reply(text(error,true));
    const auto action=args.value("action").toString();
    const auto value=args.value("value").toString().trimmed().toLower();
    auto done=[&](const QString &said){reply(text(said));};
    if (action=="add_virtual_screen") {
        const auto label=v->virtualAction->text();
        if (!v->virtualAction->isEnabled() || label!=tr("Add virtual screen")) return reply(text(label.isEmpty()?"Virtual screens are not available.":label,true));
        emit v->virtualScreenRequested(nullptr);
        return done("Asked for a virtual screen. Its window opens when the other computer has added it, which can take most of "
                    "a minute, and the person there may have to allow it. get_status lists it once it is there.");
    }
    if (action=="remove_virtual_screen") {
        int id=-1;
        if (args.contains("display")) {
            if (!s->config.screens.value(index).virtualScreen) return reply(text(QString("Display %1 is not a virtual screen.").arg(index+1),true));
            id=index;
        } else if (!s->config.virtualScreens()) return reply(text("This session has no virtual screen.",true));
        emit v->virtualScreenRemoval(id);
        return done("Asked to remove the virtual screen.");
    }
    if (action=="privacy_on" || action=="privacy_off") {
        if (!(s->abilities&PrivacyMode)) return reply(text("The other computer did not allow privacy mode for this session.",true));
        s->setPrivacy(action=="privacy_on");
        return done(action=="privacy_on"?"Asked for privacy mode: the displays there go dark and their keyboard and mouse are blocked."
                                         :"Privacy mode is ending. People there can see the screen again.");
    }
    if (action=="full_screen" || action=="window") {
        if (v->window()->isFullScreen()!=(action=="full_screen")) v->toggle();
        return done(action=="full_screen"?"The window is full screen.":"The window is no longer full screen.");
    }
    if (action=="focus_display") {emit v->layoutRequested(Viewer::Focus,index);return done(QString("Display %1 is in front.").arg(index+1));}
    if (action=="tile_displays") {emit v->layoutRequested(Viewer::Tile,0);return done("The displays are tiled.");}
    if (action=="as_tab") {TabWindow::add(v,TabWindow::Front);v->comeForward();return done(QString("Display %1 is a tab of the window that sessions share.").arg(index+1));}
    if (action=="own_window") {
        if (auto *tabs=TabWindow::of(v)) tabs->takeOut(v);
        else {TabWindow::release(v);v->comeForward();} // Its tab may be closed.
        return done(QString("Display %1 has a window of its own.").arg(index+1));
    }
    if (action=="bring_to_front") {s->focus();return done(QString("Session %1 is in front.").arg(s->number));}
    if (action=="mute" || action=="unmute") {
        if (!v->sound) return reply(text("This session has no sound.",true));
        emit v->muted(action=="mute");
        return done(action=="mute"?"Sound is muted.":"Sound is on.");
    }
    if (action=="set_resolution") {
        if (v->modes.isEmpty()) return reply(text("The other computer does not offer resolutions for this display.",true));
        if (value=="restore") {emit v->modeRestore();return done("Asked to restore the original resolution.");}
        int chosen=-1;
        if (value=="match_window") {
            const auto current=v->currentMode>=0?v->modes[v->currentMode]:DisplayMode{};
            const auto *picture=v->findChild<QWidget *>("desktop");
            chosen=closestMode(v->modes,(picture?picture->size():v->size())*v->devicePixelRatioF(),current);
        } else {
            const auto parts=QString(value).replace(QChar(0xd7),'x').split('x');
            const QSize wanted(parts.value(0).trimmed().toInt(),parts.value(1).trimmed().toInt());
            for (int i=0;i<v->modes.size() && chosen<0;++i) if (v->modes[i].pixels==wanted) chosen=i;
        }
        if (chosen<0) {
            QStringList options;
            for (const auto &mode:v->modes) options<<describe(mode);
            return reply(text("No such resolution here. Offered: "+options.join(", ")+", match_window or restore.",true));
        }
        emit v->modeRequested(v->modes[chosen]);
        return done("Asked for "+describe(v->modes[chosen])+". The person there may have to allow it.");
    }
    if (action=="ctrl_alt_delete") {
        if (!s->config.securityKeys) return reply(text("This computer can't receive Ctrl+Alt+Delete.",true));
        return send(s,index,{Input{Action::WindowsSecurity}},0,[reply]{reply(text("Sent Ctrl+Alt+Delete."));});
    }
    if (action=="restart_computer" || action=="shut_down_computer" || action=="restart_safe_mode") {
        const int power=action=="shut_down_computer"?ShutDown:action=="restart_safe_mode"?SafeMode:Restart;
        if (!(s->abilities&PowerControl) || !(s->powerActions&power))
            return reply(text("The other computer does not let this session ask for that.",true));
        QMetaObject::invokeMethod(s->transport,[l=s->transport,power]{l->requestPower(power);});
        return done("Asked the other computer. The person there has to allow it unless this device may do it without asking.");
    }
    if (action=="open_tools") {
        if (!s->tools->enabled()) return reply(text("This session has no session tools.",true));
        s->tools->present();
        return done("The session tools window is open. Use ui_snapshot to read and use it.");
    }
    if (action=="browse_files") {
        if (!s->tools->canBrowseFiles()) return reply(text("This session can't browse shared files.",true));
        s->tools->browseFiles();
        return done("Shared files are open in the session tools window. Use ui_snapshot to read them.");
    }
    reply(text("Unknown action "+action+".",true));
}

QJsonObject McpTools::settings(const QJsonObject &args) {
    auto *h=home;
    QStringList changed,problems;
    auto *comeBack=h->findChild<QComboBox *>("resumeVisits");
    const auto values=args.value("values").toObject();
    for (auto it=values.begin();it!=values.end();++it) {
        const auto name=it.key();
        const auto value=it.value();
        const auto word=value.toVariant().toString().trimmed().toLower();
        if (name=="video_mode") {
            int found=-1;
            for (int i=0;i<modeNames.size();++i) if (!modeNames[i].compare(word,Qt::CaseInsensitive)) found=i;
            auto *button=found>=0?h->modes->button(found):nullptr;
            if (!button) problems<<"video_mode is Motion, Studio, Lossless or Weave.";
            else if (!button->isEnabled()) problems<<modeNames[found]+" needs "+QString::fromUtf8(brand::name)+" Full.";
            else {button->click();changed<<name;}
        } else if (name=="resolution") {
            const int lines=word=="native"?0:QString(word).remove('p').toInt();
            const int index=h->resolutions->findData(lines);
            if (index<0) problems<<"resolution is native, 2160p, 1440p, 1080p, 720p or 540p.";
            else {h->resolutions->setCurrentIndex(index);changed<<name;}
        } else if (name=="frame_rate") {
            const int index=h->rates->findData(QString(word).remove("fps").trimmed().toInt());
            if (index<0) problems<<"frame_rate is 30, 60, 90 or 120.";
            else {h->rates->setCurrentIndex(index);changed<<name;}
        } else if (name=="target_mbps") {
            const int mbps=QString(word).remove("mbps").trimmed().toInt();
            if (mbps<5 || mbps>500) problems<<"target_mbps is from 5 to 500.";
            else {h->mbps->setValue(mbps);changed<<name;}
        } else if (name=="allow_internet_connections") {
            if (!value.isBool()) problems<<"allow_internet_connections is true or false.";
            else if (!h->internetAccess->isEnabled()) problems<<"allow_internet_connections can't change here: "+h->internetAccess->toolTip();
            else {h->internetAccess->setChecked(value.toBool());changed<<name;}
        } else if (name=="open_sessions_on") {
            const int monitor=word=="automatic"?0:word.toInt();
            if (monitor<0 || monitor>=h->destination->count()) problems<<QString("open_sessions_on is automatic or a monitor from 1 to %1.").arg(h->destination->count()-1);
            else {h->destination->setCurrentIndex(monitor);changed<<name;}
        } else if (name=="lost_visits_continue") {
            const int seconds=word=="off"?0:word.toInt();
            const int index=comeBack?comeBack->findData(seconds):-1;
            if (index<0) problems<<"lost_visits_continue is 0, 60, 120 or 300 seconds.";
            else {comeBack->setCurrentIndex(index);changed<<name;}
        } else if (name=="theme") {
            if (word!="dark" && word!="light") problems<<"theme is light or dark.";
            else {h->setTheme(word=="dark");changed<<name;}
        } else problems<<"Unknown setting "+name+".";
    }
    QStringList modes;
    for (int i=0;i<modeNames.size();++i) if (h->modes->button(i)->isEnabled()) modes<<modeNames[i];
    QStringList out;
    if (!changed.isEmpty()) out<<"Changed: "+changed.join(", ")+". New connections use them.";
    if (!problems.isEmpty()) out<<"Not changed: "+problems.join(" ");
    out<<"video_mode: "+modeNames.value(h->modes->checkedId())+" (available: "+modes.join(", ")+")";
    out<<"resolution: "+h->resolutions->currentText().toLower();
    out<<"frame_rate: "+QString::number(h->rates->currentData().toInt());
    out<<"target_mbps: "+QString::number(h->mbps->value())+(h->mbps->isHidden()?" (Lossless has no limit)":"");
    out<<QString("allow_internet_connections: %1%2").arg(h->internetAccess->isChecked()?"true":"false")
            .arg(h->internetAccess->isEnabled()?QString():" (fixed: "+h->internetAccess->toolTip()+")");
    QStringList monitors;
    for (int i=1;i<h->destination->count();++i) monitors<<QString("%1 = %2").arg(i).arg(h->destination->itemText(i).simplified());
    out<<"open_sessions_on: "+(h->destination->currentIndex()?QString::number(h->destination->currentIndex()):QString("automatic"))+
         " (monitors: "+monitors.join("; ")+")";
    if (comeBack) out<<"lost_visits_continue: "+QString::number(comeBack->currentData().toInt())+" seconds";
    out<<QString("theme: %1").arg(ui::darkMode()?"dark":"light");
    return text(out.join('\n'),changed.isEmpty() && !problems.isEmpty());
}

QJsonObject McpTools::allowedDevices(const QJsonObject &args) {
    auto *h=home;
    if (h->team->signedIn() || h->team->managed()) return text("A team workspace does not use saved access on this computer.",true);
    const auto action=args.value("action").toString("list");
    const auto devices=Saved::devices(true);
    auto describeDevice=[](const Saved::Device &d){
        QStringList can{d.control?"view and control":"view only",d.local?"same network only":"internet or local network"};
        if (d.files) can<<"file sharing";
        can<<(d.clipboard && d.control?"clipboard":"no clipboard");
        if (d.byItself) can<<"came in by address";
        if (d.gamepads) can<<"gamepads";
        if (d.privacy) can<<"privacy mode";
        if (d.displayChanges) can<<"display changes without asking";
        if (d.powerControls) can<<"restart and shut down without asking";
        if (d.terminal) can<<"terminal, files and ports";
        if (d.recording) can<<"recording";
        if (d.lockAfter) can<<"locks this computer when it leaves";
        if (d.everySession) can<<"sessions of other signed-in people";
        return d.name+" · ID "+deviceId(d.key)+" · "+can.join(", ");
    };
    if (action=="list") {
        if (Managed::denied("savedAccess")) return text("Saved access is off on this computer. Your workspace set it.");
        if (devices.isEmpty()) return text("No device is always allowed. Every connection needs approval.");
        QStringList out;
        for (const auto &d:devices) out<<describeDevice(d);
        return text(out.join('\n'));
    }
    const auto wanted=args.value("device").toString();
    const Saved::Device *device=nullptr;
    for (const auto &d:devices) if (matches(d,wanted)) {device=&d;break;}
    if (!device) return text("No allowed device is called "+wanted+". Use action list.",true);
    // Through the same menu as in Settings, Allowed devices.
    h->refreshDevices();
    QMenu *entry=nullptr;
    for (auto *item:h->allowedDevices->menu()->actions()) if (item->menu() && item->text()==deviceTitle(*device)) entry=item->menu();
    if (!entry) return text("That device is not listed in Settings, Allowed devices.",true);
    auto find=[entry](const QString &name,const QString &label)->QAction *{
        for (auto *item:entry->actions()) if ((!name.isEmpty() && item->objectName()==name) || (!label.isEmpty() && item->text()==label)) return item;
        return nullptr;
    };
    if (action=="remove") {
        auto *remove=find({},"Remove access");
        if (!remove) return text("This device can't be removed here.",true);
        remove->trigger();
        return text(device->name+" may no longer connect without asking.");
    }
    if (action!="update") return text("action is list, remove or update.",true);
    QStringList said;
    if (args.contains("file_sharing")) {
        auto *files=find({},"File sharing");
        if (args.value("file_sharing").toBool()) said<<"File sharing can only be turned back on with a new invitation.";
        else if (files) {files->trigger();said<<"Saved file sharing is off.";}
    }
    for (const auto &[option,name]:QList<std::pair<const char *,QString>>{{"clipboard","allowClipboard"},{"display_changes","allowDisplayChanges"},{"power_controls","allowPower"}}) {
        if (!args.contains(option)) continue;
        auto *grant=find(name,{});
        if (!grant) continue;
        if (grant->isChecked()!=args.value(option).toBool()) grant->trigger();
        said<<QString("%1 %2.").arg(option).arg(args.value(option).toBool()?"allowed without asking":"needs a question each time");
    }
    if (said.isEmpty()) return text("Say what to change: file_sharing, display_changes or power_controls.",true);
    return text(device->name+": "+said.join(" "));
}

QJsonObject McpTools::helpSearch(const QJsonObject &args) {
    const auto query=args.value("query").toString().trimmed();
    if (query.isEmpty()) return text("Give a query.",true);
    auto found=searchGuides(query);
    if (found.trimmed().isEmpty()) return text("Nothing in the guides matches "+query+".");
    if (found.size()>8000) found=found.left(8000)+"\n…";
    return text(found);
}

QJsonObject McpTools::log(const QJsonObject &args) {
    QFile file(Log::file());
    if (Log::file().isEmpty() || !file.open(QIODevice::ReadOnly)) return text("This process writes no log file.",true);
    if (file.size()>4*1024*1024) file.seek(file.size()-4*1024*1024);
    auto lines=QString::fromUtf8(file.readAll()).split('\n',Qt::SkipEmptyParts);
    if (const auto filter=args.value("contains").toString();!filter.isEmpty())
        lines.removeIf([&filter](const QString &line){return !line.contains(filter,Qt::CaseInsensitive);});
    const int count=qBound(1,args.value("lines").toInt(60),500);
    if (lines.size()>count) lines=lines.mid(lines.size()-count);
    return text(lines.isEmpty()?QString("No matching lines."):QDir::toNativeSeparators(Log::file())+":\n"+lines.join('\n'));
}

void McpTools::waitFor(const QJsonObject &args,Reply reply) {
    auto *h=home;
    const auto event=args.value("event").toString();
    const int seconds=qBound(1,args.value("seconds").toInt(30),longestWait);
    std::function<bool()> ready;
    if (event=="viewer_request") ready=[h]{return h->link && h->hosting && h->allow->isVisible();};
    else if (event=="invitation_ready") ready=[h]{return !h->invite->text().isEmpty();};
    else if (event=="sharing") ready=[h]{return h->sharing;};
    else if (event=="sharing_ended") ready=[h]{return !h->sharing && !(h->link && h->hosting);};
    else if (event=="connected") {
        const int counter=sessionsBefore;
        ready=[h,counter]{return std::any_of(h->sessions.begin(),h->sessions.end(),[counter](ViewingSession *s){return s->number>counter && !s->ending();});};
    } else if (event=="session_ended") {
        QList<QPointer<ViewingSession>> watched;
        QString error;
        if (args.contains("session")) {
            auto *s=session(args,error);
            if (!s) return reply(text(error,true));
            watched<<s;
        } else for (auto *s:h->sessions) watched<<s;
        if (watched.isEmpty()) return reply(text("No session is open."));
        ready=[watched]{return std::any_of(watched.begin(),watched.end(),[](const QPointer<ViewingSession> &s){return !s || s->ending();});};
    } else if (event=="idle") ready=[h]{return !h->busy() && h->sessions.isEmpty();};
    else if (event=="prompt") ready=[this]{return !prompts().isEmpty();};
    else if (event=="text") {
        const auto wanted=args.value("text").toString().trimmed();
        if (wanted.isEmpty()) return reply(text("Give the text to wait for.",true));
        ready=[this,wanted]{return snapshotLines(windows()).join('\n').contains(wanted,Qt::CaseInsensitive);};
    } else if (event=="screen_change") {
        QString error;
        auto *s=session(args,error);
        if (!s) return reply(text(error,true));
        int index=0;
        if (!display(s,args,index,error)) return reply(text(error,true));
        const auto before=s->pictures[size_t(index)].sequence;
        ready=[guard=QPointer(s),index,before]{return !guard || guard->pictures[size_t(index)].sequence!=before;};
    } else return reply(text("Unknown event "+event+".",true));
    poll(seconds*1000,ready,[this,event,seconds,reply](bool met){
        auto now=status().value("content").toArray().first().toObject().value("text").toString();
        reply(text((met?"Happened: "+event+".":QString("Timed out after %1 seconds waiting for %2.").arg(seconds).arg(event))+"\n\n"+now));
    });
}
}
