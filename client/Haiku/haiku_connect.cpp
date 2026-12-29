// The connection window: saved servers, sign-in, display and picture choices. Connect starts this program again with the
// matching FreeRDP options; the password goes to it on standard input, so it never shows in the list of processes.
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <Application.h>
#include <Button.h>
#include <CheckBox.h>
#include <File.h>
#include <FindDirectory.h>
#include <KeyStore.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Messenger.h>
#include <OS.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <ScrollView.h>
#include <String.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include "haiku_connect.h"

extern char** environ;

namespace {

enum {
	kConnect = 'conn',
	kSave = 'save',
	kRemove = 'remv',
	kSelected = 'slct',
	kChoice = 'chce',
	kEnded = 'endd'
};

// A menu of fixed choices; what is stored is the choice's value, not its place in the list.
struct Choice {
	const char* label;
	const char* value;
};

const Choice kDisplays[] = { { "Full screen", "full" }, { "Window", "window" },
	{ "Resizable window (scaled)", "scaled" } };
const Choice kSizes[] = { { "1280 x 720", "1280x720" }, { "1600 x 900", "1600x900" }, { "1920 x 1080", "1920x1080" },
	{ "2560 x 1440", "2560x1440" }, { "1024 x 768", "1024x768" } };
const Choice kFormats[] = { { "Automatic", "" }, { "H.264 (AVC420)", "AVC420" }, { "H.264, full colour (AVC444)", "AVC444" },
	{ "RemoteFX", "RFX" } };
const Choice kNetworks[] = { { "Detect", "auto" }, { "Local network", "lan" }, { "Broadband", "broadband" },
	{ "Slow line", "modem" } };

#define COUNT(a) ((int32)(sizeof(a) / sizeof(a[0])))

BMenuField* choice_field(const char* name, const char* label, const Choice* choices, int32 count)
{
	BPopUpMenu* menu = new BPopUpMenu(name);
	for (int32 i = 0; i < count; i++) {
		BMessage* message = new BMessage(kChoice);
		message->AddString("value", choices[i].value);
		menu->AddItem(new BMenuItem(choices[i].label, message));
	}
	menu->ItemAt(0)->SetMarked(true);
	return new BMenuField(name, label, menu);
}

BString chosen(BMenuField* field)
{
	BMenuItem* item = field->Menu()->FindMarked();
	const char* value = NULL;
	if (item == NULL || item->Message() == NULL || item->Message()->FindString("value", &value) != B_OK)
		return BString();
	return BString(value);
}

void choose(BMenuField* field, const char* value)
{
	BMenu* menu = field->Menu();
	for (int32 i = 0; i < menu->CountItems(); i++) {
		const char* one = NULL;
		if (menu->ItemAt(i)->Message()->FindString("value", &one) == B_OK && strcmp(one, value) == 0) {
			menu->ItemAt(i)->SetMarked(true);
			return;
		}
	}
	menu->ItemAt(0)->SetMarked(true);
}

status_t settings_path(BPath& path)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	return status == B_OK ? path.Append("freerdp_gfx_servers") : status;
}

// the passwords the user asked to keep are in the system's keystore, not in the settings file
BString key_name(const BString& server, const BString& port)
{
	BString name("freerdp_gfx:");
	name << server << ":" << port;
	return name;
}

bool stored_password(const BString& server, const BString& port, const BString& user, BString& password)
{
	BKeyStore store;
	BPasswordKey key;
	if (store.GetKey(B_KEY_TYPE_PASSWORD, key_name(server, port), user, false, key) != B_OK)
		return false;
	password = key.Password();
	return true;
}

void forget_password(const BString& server, const BString& port, const BString& user)
{
	BKeyStore store;
	BPasswordKey key;
	if (store.GetKey(B_KEY_TYPE_PASSWORD, key_name(server, port), user, false, key) == B_OK)
		store.RemoveKey(key);
}

status_t keep_password(const BString& server, const BString& port, const BString& user, const BString& password)
{
	forget_password(server, port, user);
	BKeyStore store;
	BPasswordKey key(password.String(), B_KEY_PURPOSE_NETWORK, key_name(server, port).String(), user.String());
	return store.AddKey(key);
}

struct Session {
	pid_t pid;
	BMessenger window;
	BString server;
};

int32 wait_for_session(void* data)
{
	Session* session = (Session*)data;
	int status = 0;
	pid_t done;
	do
		done = waitpid(session->pid, &status, 0);
	while (done < 0 && errno == EINTR);

	BMessage message(kEnded);
	message.AddInt32("result", done == session->pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1);
	message.AddString("server", session->server);
	session->window.SendMessage(&message);
	delete session;
	return 0;
}

class ConnectWindow : public BWindow {
public:
	ConnectWindow(const char* program)
		:
		BWindow(BRect(100, 100, 800, 500), "FreeRDP GFX", B_TITLED_WINDOW,
			B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fProgram(program)
	{
		fList = new BListView("servers");
		fList->SetSelectionMessage(new BMessage(kSelected));
		fList->SetInvocationMessage(new BMessage(kConnect));
		BScrollView* scroll = new BScrollView("scroll", fList, 0, false, true);
		scroll->SetExplicitMinSize(BSize(190, 100));

		fServer = new BTextControl("server", "Server:", "", NULL);
		fPort = new BTextControl("port", "Port:", "3389", NULL);
		fUser = new BTextControl("user", "User name:", "", NULL);
		fDomain = new BTextControl("domain", "Domain:", "", NULL);
		fPassword = new BTextControl("password", "Password:", "", NULL);
		fPassword->TextView()->HideTyping(true);
		fRemember = new BCheckBox("remember", "Remember the password", NULL);

		fDisplay = choice_field("display", "Display:", kDisplays, COUNT(kDisplays));
		BPopUpMenu* monitors = new BPopUpMenu("monitor");
		BMessage* mainScreen = new BMessage(kChoice);
		mainScreen->AddString("value", "");
		monitors->AddItem(new BMenuItem("Main monitor", mainScreen));
		int32 count = 0;
		BScreen screen;
		do
			count++;
		while (count < 8 && screen.SetToNext() == B_OK);
		// Haiku has one screen, which two monitors combined into one wide or tall desktop share
		if (count == 1) {
			BScreen whole;
			display_mode mode;
			if (whole.GetMode(&mode) == B_OK && (mode.virtual_width == 2 * mode.timing.h_display
					|| mode.virtual_height == 2 * mode.timing.v_display))
				count = 2;
		}
		for (int32 i = 0; count > 1 && i < count; i++) {
			// the same numbers as /monitors: from the left, then from the top
			BString label("Monitor ");
			label << i + 1;
			if (count == 2)
				label << (i == 0 ? " (left or top)" : " (right or bottom)");
			BString value;
			value << i;
			BMessage* message = new BMessage(kChoice);
			message->AddString("value", value);
			monitors->AddItem(new BMenuItem(label, message));
		}
		monitors->ItemAt(0)->SetMarked(true);
		fMonitor = new BMenuField("monitor", "Monitor:", monitors);
		fSize = choice_field("size", "Window size:", kSizes, COUNT(kSizes));

		fFormat = choice_field("format", "Picture:", kFormats, COUNT(kFormats));
		fNetwork = choice_field("network", "Network:", kNetworks, COUNT(kNetworks));
		fClipboard = new BCheckBox("clipboard", "Share the clipboard", NULL);
		fClipboard->SetValue(B_CONTROL_ON);
		fSound = new BCheckBox("sound", "Play the server's sound here", NULL);
		fOther = new BTextControl("other", "Other options:", "", NULL);

		fStatus = new BStringView("status", "");
		fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fStatus->SetTruncation(B_TRUNCATE_END);
		BButton* connect = new BButton("connect", "Connect", new BMessage(kConnect));
		BButton* save = new BButton("save", "Save", new BMessage(kSave));
		BButton* remove = new BButton("remove", "Remove", new BMessage(kRemove));

		BLayoutBuilder::Group<>(this, B_HORIZONTAL)
			.SetInsets(B_USE_WINDOW_INSETS)
			.AddGroup(B_VERTICAL)
				.Add(new BStringView("saved", "Saved servers"))
				.Add(scroll)
				.AddGroup(B_HORIZONTAL)
					.Add(save)
					.Add(remove)
				.End()
			.End()
			.AddGroup(B_VERTICAL)
				.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
					.AddTextControl(fServer, 0, 0)
					.AddTextControl(fPort, 0, 1)
					.AddTextControl(fUser, 0, 2)
					.AddTextControl(fDomain, 0, 3)
					.AddTextControl(fPassword, 0, 4)
					.Add(fRemember, 1, 5)
					.AddMenuField(fDisplay, 0, 6)
					.AddMenuField(fMonitor, 0, 7)
					.AddMenuField(fSize, 0, 8)
					.AddMenuField(fFormat, 0, 9)
					.AddMenuField(fNetwork, 0, 10)
					.Add(fClipboard, 1, 11)
					.Add(fSound, 1, 12)
					.AddTextControl(fOther, 0, 13)
				.End()
				.AddGlue()
				.Add(fStatus)
				.AddGroup(B_HORIZONTAL)
					.AddGlue()
					.Add(connect)
				.End()
			.End();

		fServer->SetExplicitMinSize(BSize(330, B_SIZE_UNSET));
		SetDefaultButton(connect);
		_Load();
		_Enable();
		if (fList->CountItems() > 0)
			fList->Select(0);
		fServer->MakeFocus(true);
		CenterOnScreen();
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kChoice:
				_Enable();
				break;
			case kSelected:
				_Show(fList->CurrentSelection());
				break;
			case kSave:
				_Save();
				break;
			case kRemove:
				_Remove();
				break;
			case kConnect:
				_Connect();
				break;
			case kEnded:
				_Ended(message->GetInt32("result", -1), message->GetString("server", ""));
				break;
			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	void _Say(const char* text)
	{
		fStatus->SetText(text);
		fStatus->SetToolTip(text);
	}

	void _Enable()
	{
		bool full = chosen(fDisplay) == "full";
		fMonitor->SetEnabled(full && fMonitor->Menu()->CountItems() > 1);
		fSize->SetEnabled(!full);
	}

	// what the fields say, as it is saved
	BMessage _Fields()
	{
		BMessage server;
		server.AddString("server", BString(fServer->Text()).Trim());
		server.AddString("port", BString(fPort->Text()).Trim());
		server.AddString("user", fUser->Text());
		server.AddString("domain", fDomain->Text());
		server.AddBool("remember", fRemember->Value() == B_CONTROL_ON);
		server.AddString("display", chosen(fDisplay));
		server.AddString("monitor", chosen(fMonitor));
		server.AddString("size", chosen(fSize));
		server.AddString("format", chosen(fFormat));
		server.AddString("network", chosen(fNetwork));
		server.AddBool("clipboard", fClipboard->Value() == B_CONTROL_ON);
		server.AddBool("sound", fSound->Value() == B_CONTROL_ON);
		server.AddString("other", fOther->Text());
		return server;
	}

	static BString _Label(const BMessage& server)
	{
		BString label;
		BString user = server.GetString("user", "");
		if (user.Length() > 0)
			label << user << " @ ";
		label << server.GetString("server", "");
		BString port = server.GetString("port", "3389");
		if (port != "3389" && port.Length() > 0)
			label << ":" << port;
		return label;
	}

	void _Show(int32 index)
	{
		if (index < 0 || index >= (int32)fServers.size())
			return;
		const BMessage& server = fServers[index];
		fServer->SetText(server.GetString("server", ""));
		fPort->SetText(server.GetString("port", "3389"));
		fUser->SetText(server.GetString("user", ""));
		fDomain->SetText(server.GetString("domain", ""));
		fRemember->SetValue(server.GetBool("remember", false) ? B_CONTROL_ON : B_CONTROL_OFF);
		choose(fDisplay, server.GetString("display", "full"));
		choose(fMonitor, server.GetString("monitor", ""));
		choose(fSize, server.GetString("size", "1280x720"));
		choose(fFormat, server.GetString("format", ""));
		choose(fNetwork, server.GetString("network", "auto"));
		fClipboard->SetValue(server.GetBool("clipboard", true) ? B_CONTROL_ON : B_CONTROL_OFF);
		fSound->SetValue(server.GetBool("sound", false) ? B_CONTROL_ON : B_CONTROL_OFF);
		fOther->SetText(server.GetString("other", ""));

		// a saved password is read only when connecting: the keystore asks before it gives one out, and the window
		// would stand empty behind the question
		fPassword->SetText("");
		_Say(server.GetBool("remember", false) ? "Leave the password empty to use the saved one." : "");
		_Enable();
	}

	void _Load()
	{
		BPath path;
		BFile file;
		BMessage saved;
		if (settings_path(path) != B_OK || file.SetTo(path.Path(), B_READ_ONLY) != B_OK || saved.Unflatten(&file) != B_OK)
			return;
		BMessage server;
		for (int32 i = 0; saved.FindMessage("server", i, &server) == B_OK; i++) {
			fServers.push_back(server);
			fList->AddItem(new BStringItem(_Label(server)));
		}
	}

	status_t _Store()
	{
		BMessage saved;
		for (size_t i = 0; i < fServers.size(); i++)
			saved.AddMessage("server", &fServers[i]);
		BPath path;
		status_t status = settings_path(path);
		if (status != B_OK)
			return status;
		BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		status = file.InitCheck();
		return status == B_OK ? saved.Flatten(&file) : status;
	}

	// the saved entry of the same server, port and user
	int32 _Find(const BMessage& server)
	{
		BString label = _Label(server);
		for (size_t i = 0; i < fServers.size(); i++) {
			if (_Label(fServers[i]) == label)
				return (int32)i;
		}
		return -1;
	}

	void _Save()
	{
		BMessage server = _Fields();
		if (BString(server.GetString("server", "")).Length() == 0) {
			_Say("Enter a server first.");
			return;
		}
		int32 index = _Find(server);
		// (the keystore is left alone for a server that never had a password kept: it asks the user each time)
		const bool kept = index >= 0 && fServers[index].GetBool("remember", false);
		if (index < 0) {
			index = (int32)fServers.size();
			fServers.push_back(server);
			fList->AddItem(new BStringItem(_Label(server)));
		} else
			fServers[index] = server;

		status_t status = _Store();
		const char* said = status == B_OK ? "Saved." : "Could not save the server list.";
		if (server.GetBool("remember", false)) {
			// an empty box leaves what is kept
			if (strlen(fPassword->Text()) > 0 && keep_password(server.GetString("server", ""), server.GetString("port", ""),
					server.GetString("user", ""), fPassword->Text()) != B_OK)
				said = "Saved, but the keystore did not take the password.";
		} else if (kept)
			forget_password(server.GetString("server", ""), server.GetString("port", ""), server.GetString("user", ""));
		_Say(said);
	}

	void _Remove()
	{
		int32 index = fList->CurrentSelection();
		if (index < 0)
			return;
		const BMessage& server = fServers[index];
		if (server.GetBool("remember", false))
			forget_password(server.GetString("server", ""), server.GetString("port", "3389"), server.GetString("user", ""));
		fServers.erase(fServers.begin() + index);
		delete fList->RemoveItem(index);
		_Say(_Store() == B_OK ? "Removed." : "Could not save the server list.");
	}

	void _Connect()
	{
		BMessage server = _Fields();
		BString host = server.GetString("server", "");
		BString user = server.GetString("user", "");
		if (host.Length() == 0 || user.Length() == 0) {
			_Say("Enter a server and a user name.");
			return;
		}
		BString password = fPassword->Text();
		if (password.Length() == 0 && fRemember->Value() == B_CONTROL_ON)
			stored_password(host, server.GetString("port", ""), user, password);
		if (password.Length() == 0) {
			_Say("Enter the password.");
			return;
		}
		if (fRemember->Value() == B_CONTROL_ON)
			_Save();

		std::vector<std::string> arguments;
		arguments.push_back(fProgram.String());
		BString option("/v:");
		// an IPv6 address needs brackets before a port can follow
		if (host.FindFirst(':') >= 0 && host.FindFirst('[') < 0)
			option << "[" << host << "]";
		else
			option << host;
		if (BString(server.GetString("port", "")).Length() > 0)
			option << ":" << server.GetString("port", "");
		arguments.push_back(option.String());
		arguments.push_back(std::string("/u:") + user.String());
		if (strlen(server.GetString("domain", "")) > 0)
			arguments.push_back(std::string("/d:") + server.GetString("domain", ""));

		BString display = server.GetString("display", "full");
		BString format = server.GetString("format", "");
		arguments.push_back(format.Length() > 0 ? std::string("/gfx:") + format.String() : std::string("/gfx"));
		arguments.push_back(std::string("/network:") + server.GetString("network", "auto"));
		if (display == "full") {
			arguments.push_back("/f");
			if (fMonitor->IsEnabled() && strlen(server.GetString("monitor", "")) > 0)
				arguments.push_back(std::string("/monitors:") + server.GetString("monitor", ""));
		} else if (display == "window")
			arguments.push_back(std::string("/size:") + server.GetString("size", "1280x720"));
		else
			arguments.push_back(std::string("/smart-sizing:") + server.GetString("size", "1280x720"));
		arguments.push_back(server.GetBool("clipboard", true) ? "+clipboard" : "-clipboard");
		if (server.GetBool("sound", false))
			arguments.push_back("/sound");

		// the rest, as typed, split at spaces
		BString other = server.GetString("other", "");
		int32 from = 0;
		while (from < other.Length()) {
			int32 end = other.FindFirst(' ', from);
			if (end < 0)
				end = other.Length();
			if (end > from)
				arguments.push_back(std::string(other.String() + from, end - from));
			from = end + 1;
		}

		BString problem = _Start(arguments, password.String(), host);
		if (problem.Length() > 0)
			_Say(problem);
		else
			_Say(BString("Connecting to ") << host << "...");
	}

	// empty when the session is running
	BString _Start(const std::vector<std::string>& arguments, const char* password, const BString& host)
	{
		std::vector<char*> argv;
		for (size_t i = 0; i < arguments.size(); i++)
			argv.push_back(const_cast<char*>(arguments[i].c_str()));
		argv.push_back(NULL);

		std::string mark = HAIKU_SESSION_VARIABLE "=1";
		std::vector<char*> environment;
		for (char** one = environ; *one != NULL; one++)
			environment.push_back(*one);
		environment.push_back(const_cast<char*>(mark.c_str()));
		environment.push_back(NULL);

		int fds[2];
		if (pipe(fds) != 0)
			return "Could not start the session.";

		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_adddup2(&actions, fds[0], STDIN_FILENO);
		posix_spawn_file_actions_addclose(&actions, fds[0]);
		posix_spawn_file_actions_addclose(&actions, fds[1]);
		pid_t pid = -1;
		int error = posix_spawnp(&pid, argv[0], &actions, NULL, &argv[0], &environment[0]);
		posix_spawn_file_actions_destroy(&actions);
		close(fds[0]);
		if (error != 0) {
			close(fds[1]);
			return "Could not start the session.";
		}

		std::string line = std::string(password) + "\n";
		if (write(fds[1], line.data(), line.size()) != (ssize_t)line.size())
			fprintf(stderr, "freerdp_gfx: the password did not reach the session\n");
		close(fds[1]);

		Session* session = new Session;
		session->pid = pid;
		session->window = BMessenger(this);
		session->server = host;
		thread_id thread = spawn_thread(wait_for_session, "session", B_NORMAL_PRIORITY, session);
		if (thread < 0 || resume_thread(thread) != B_OK)
			delete session;
		return BString();
	}

	void _Ended(int32 result, const char* host)
	{
		BString said;
		if (result == HAIKU_SESSION_OK)
			said << "The session with " << host << " ended.";
		else if (result == HAIKU_SESSION_SIGN_IN_FAILED)
			said << "Sign-in failed: check the user name and password.";
		else if (result == HAIKU_SESSION_NO_CONNECTION)
			said << "Could not connect to " << host << ".";
		else
			said << "The session with " << host << " stopped. Run freerdp_gfx in Terminal to see why.";
		_Say(said);
	}

	BString fProgram;
	std::vector<BMessage> fServers;
	BListView* fList;
	BTextControl* fServer;
	BTextControl* fPort;
	BTextControl* fUser;
	BTextControl* fDomain;
	BTextControl* fPassword;
	BTextControl* fOther;
	BCheckBox* fRemember;
	BCheckBox* fClipboard;
	BCheckBox* fSound;
	BMenuField* fDisplay;
	BMenuField* fMonitor;
	BMenuField* fSize;
	BMenuField* fFormat;
	BMenuField* fNetwork;
	BStringView* fStatus;
};

}	// namespace

int haiku_connect_window(const char* program)
{
	// a session that ends before reading its password must not take the window with it
	signal(SIGPIPE, SIG_IGN);
	BApplication app("application/x-vnd.freerdp");
	(new ConnectWindow(program))->Show();
	app.Run();
	return 0;
}
