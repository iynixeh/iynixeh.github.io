// remind.cpp - a simple schedule / to-do reminder (macOS notifications + auto-start)
//
// Build:  g++ -std=c++17 -O2 remind.cpp -o remind
//
// Usage:
//   ./remind add "2026-11-27 15:30" "Study for chem test"
//   ./remind list
//   ./remind done "2"
//   ./remind delete "2"
//   ./remind watch        (checks for due tasks and notifies you)
//   ./remind install      (macOS: start "watch" automatically at login)
//   ./remind uninstall    (macOS: stop auto-starting)

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace fs = std::filesystem;

struct Task {
    int id;
    std::time_t due;
    bool done;
    std::string title;
};

// ---------- file locations (fixed, so auto-start works from anywhere) ----------

std::string homeDir() {
    const char* h = std::getenv("HOME");
    return h ? h : ".";
}

fs::path dataDir() { return fs::path(homeDir()) / ".remind"; }
fs::path dataFile() { return dataDir() / "reminders.txt"; }

// ---------- storage (one task per line: id|due|done|title) ----------

std::vector<Task> loadTasks() {
    std::vector<Task> tasks;
    std::ifstream in(dataFile());
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        std::string id, due, done, title;
        if (!std::getline(ss, id, '|') || !std::getline(ss, due, '|') ||
            !std::getline(ss, done, '|') || !std::getline(ss, title))
            continue;
        try {
            tasks.push_back({std::stoi(id), static_cast<std::time_t>(std::stoll(due)),
                             done == "1", title});
        } catch (...) { /* skip malformed lines */ }
    }
    return tasks;
}

void saveTasks(const std::vector<Task>& tasks) {
    fs::create_directories(dataDir());
    std::ofstream out(dataFile(), std::ios::trunc);
    for (const auto& t : tasks)
        out << t.id << '|' << t.due << '|' << (t.done ? 1 : 0) << '|' << t.title << '\n';
}

// If you used the earlier version, bring its reminders.txt along.
void migrateOldFile() {
    if (fs::exists("reminders.txt") && !fs::exists(dataFile())) {
        fs::create_directories(dataDir());
        fs::copy_file("reminders.txt", dataFile());
        std::cout << "Moved your existing reminders to " << dataFile().string() << "\n";
    }
}

// ---------- time helpers ----------

// Parses "YYYY-MM-DD HH:MM" (24-hour, local time). Returns -1 on failure.
std::time_t parseDateTime(const std::string& s) {
    std::tm tm{};
    std::istringstream ss(s);
    ss >> std::get_time(&tm, "%Y-%m-%d %H:%M");
    if (ss.fail()) return -1;
    tm.tm_isdst = -1;
    return std::mktime(&tm);
}

std::string formatTime(std::time_t t) {
    char buf[64];
    std::tm* tm = std::localtime(&t);
    std::strftime(buf, sizeof(buf), "%a %b %d, %I:%M %p", tm);
    return buf;
}

// ---------- running other programs (no shell, so no quoting problems) ----------

int runCommand(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execvp(argv[0], argv.data());
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// ---------- notifications ----------

std::string escapeForAppleScript(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += (c == '\n') ? ' ' : c;
    }
    return out;
}

void notify(const std::string& title, const std::string& body) {
    std::cout << "\a\n*** " << title << ": " << body << " ***\n" << std::flush;
#ifdef __APPLE__
    std::string script = "display notification \"" + escapeForAppleScript(body) +
                         "\" with title \"" + escapeForAppleScript(title) +
                         "\" sound name \"Glass\"";
    runCommand({"osascript", "-e", script});
#endif
}

// ---------- commands ----------

void addTask(const std::string& when, const std::string& title) {
    std::time_t due = parseDateTime(when);
    if (due == -1) {
        std::cerr << "Couldn't read that date. Use \"YYYY-MM-DD HH:MM\" (24-hour), "
                     "e.g. \"2026-11-27 15:30\".\n";
        return;
    }
    auto tasks = loadTasks();
    int nextId = 1;
    for (const auto& t : tasks) nextId = std::max(nextId, t.id + 1);
    tasks.push_back({nextId, due, false, title});
    saveTasks(tasks);
    std::cout << "Added #" << nextId << ": " << title << " (" << formatTime(due) << ")\n";
}

void listTasks() {
    auto tasks = loadTasks();
    if (tasks.empty()) {
        std::cout << "Nothing on your list!\n";
        return;
    }
    std::sort(tasks.begin(), tasks.end(),
              [](const Task& a, const Task& b) { return a.due < b.due; });
    std::time_t now = std::time(nullptr);
    for (const auto& t : tasks) {
        std::string status = t.done ? "[x]" : (t.due < now ? "[!]" : "[ ]");
        std::cout << status << " #" << t.id << "  " << formatTime(t.due) << "  " << t.title
                  << "\n";
    }
    std::cout << "\n[ ] upcoming   [!] overdue   [x] done\n";
}

void markDone(int id) {
    auto tasks = loadTasks();
    for (auto& t : tasks) {
        if (t.id == id) {
            t.done = true;
            saveTasks(tasks);
            std::cout << "Marked #" << id << " as done.\n";
            return;
        }
    }
    std::cerr << "No task with id " << id << ".\n";
}

void deleteTask(int id) {
    auto tasks = loadTasks();
    for (auto it = tasks.begin(); it != tasks.end(); ++it) {
        if (it->id == id) {
            tasks.erase(it);
            saveTasks(tasks);
            std::cout << "Deleted #" << id << ".\n";
            return;
        }
    }
    std::cerr << "No task with id " << id << ".\n";
}

// Checks every 15 seconds; re-reads the file each time so you can add tasks
// from another terminal while this is running. Each task alerts once per run;
// mark it done to stop it from alerting again after a restart.
void watch() {
    std::cout << "Watching for reminders... (Ctrl+C to stop)\n" << std::flush;
    std::set<int> alerted;
    while (true) {
        std::time_t now = std::time(nullptr);
        for (const auto& t : loadTasks()) {
            if (!t.done && t.due <= now && !alerted.count(t.id)) {
                alerted.insert(t.id);
                notify("Reminder", t.title + " (due " + formatTime(t.due) + ")");
            }
        }
        std::this_thread::sleep_for(std::chrono::seconds(15));
    }
}

// ---------- auto-start at login (macOS launchd) ----------

const std::string AGENT_LABEL = "com.remind.watch";

std::string executablePath() {
#ifdef __APPLE__
    char buf[PATH_MAX];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char real[PATH_MAX];
        if (realpath(buf, real)) return real;
        return buf;
    }
#endif
    return "";
}

std::string xmlEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += c;
    }
    return out;
}

fs::path plistPath() {
    return fs::path(homeDir()) / "Library" / "LaunchAgents" / (AGENT_LABEL + ".plist");
}

void installAgent() {
#ifdef __APPLE__
    std::string exe = executablePath();
    if (exe.empty()) {
        std::cerr << "Couldn't work out where this program is located.\n";
        return;
    }
    fs::create_directories(plistPath().parent_path());
    fs::create_directories(dataDir());

    std::ofstream out(plistPath(), std::ios::trunc);
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n<dict>\n"
           "  <key>Label</key><string>" << AGENT_LABEL << "</string>\n"
           "  <key>ProgramArguments</key>\n  <array>\n"
           "    <string>" << xmlEscape(exe) << "</string>\n"
           "    <string>watch</string>\n"
           "  </array>\n"
           "  <key>RunAtLoad</key><true/>\n"
           "  <key>KeepAlive</key><true/>\n"
           "  <key>StandardOutPath</key><string>"
        << xmlEscape((dataDir() / "watch.log").string()) << "</string>\n"
           "  <key>StandardErrorPath</key><string>"
        << xmlEscape((dataDir() / "watch.log").string()) << "</string>\n"
           "</dict>\n</plist>\n";
    out.close();

    std::string domain = "gui/" + std::to_string(getuid());
    runCommand({"launchctl", "bootout", domain + "/" + AGENT_LABEL});  // ignore errors
    int rc = runCommand({"launchctl", "bootstrap", domain, plistPath().string()});
    if (rc == 0) {
        std::cout << "Installed! Reminders will now run in the background and start at login.\n"
                     "Re-run './remind install' after rebuilding to restart it with the new version.\n";
    } else {
        std::cerr << "Wrote " << plistPath().string() << " but launchctl failed (code " << rc
                  << ").\nTry logging out and back in, or run:\n  launchctl bootstrap "
                  << domain << " " << plistPath().string() << "\n";
    }
#else
    std::cerr << "Auto-start is only set up for macOS.\n";
#endif
}

void uninstallAgent() {
#ifdef __APPLE__
    std::string domain = "gui/" + std::to_string(getuid());
    runCommand({"launchctl", "bootout", domain + "/" + AGENT_LABEL});
    std::error_code ec;
    fs::remove(plistPath(), ec);
    std::cout << "Auto-start removed.\n";
#else
    std::cerr << "Auto-start is only set up for macOS.\n";
#endif
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cout << "Usage:\n"
                     "  remind add \"YYYY-MM-DD HH:MM\" \"title\"\n"
                     "  remind list\n"
                     "  remind done <id>\n"
                     "  remind delete <id>\n"
                     "  remind watch\n"
                     "  remind install     (start automatically at login, macOS)\n"
                     "  remind uninstall\n";
        return 1;
    }
    std::string cmd = argv[1];
    try {
        migrateOldFile();
        if (cmd == "add" && argc >= 4) addTask(argv[2], argv[3]);
        else if (cmd == "list") listTasks();
        else if (cmd == "done" && argc >= 3) markDone(std::stoi(argv[2]));
        else if (cmd == "delete" && argc >= 3) deleteTask(std::stoi(argv[2]));
        else if (cmd == "watch") watch();
        else if (cmd == "install") installAgent();
        else if (cmd == "uninstall") uninstallAgent();
        else {
            std::cerr << "Unknown or incomplete command: " << cmd << "\n";
            return 1;
        }
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}