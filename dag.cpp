#include <windows.h>
#include <fstream>
#include <iostream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace std;

struct Job {
    string command;
    set<string> after;
    set<string> next;
};

using Graph = map<string, Job>;
using Processes = map<string, HANDLE>;

string trim(const string& text) {
    size_t first = text.find_first_not_of(" \t\r");
    if (first == string::npos) return "";
    size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

Graph readGraph(const string& path) {
    ifstream file(path);
    if (!file) throw runtime_error("Не удалось открыть " + path);
    Graph jobs;
    string line, name;
    while (getline(file, line)) {
        if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            name = trim(line.substr(1, line.size() - 2));
            if (name.empty() || name.find_first_of(" \t[]") != string::npos || jobs.count(name))
                throw runtime_error("Пустое, неверное или повторное имя " + line);
            jobs[name] = Job{};
            continue;
        }
        size_t pos = line.find('=');
        if (name.empty() || pos == string::npos) throw runtime_error("Неверная строка " + line);
        string key = trim(line.substr(0, pos));
        string value = trim(line.substr(pos + 1));
        Job& job = jobs.at(name);
        if (key == "command" && job.command.empty() && !value.empty()) {
            job.command = value;
        } else if (key == "after") {
            istringstream words(value);
            string parent;
            while (words >> parent) job.after.insert(parent);
        } else {
            throw runtime_error("Неверная строка " + line);
        }
    }
    if (file.bad()) throw runtime_error("Ошибка чтения " + path);
    if (jobs.empty()) throw runtime_error("В файле нет задач");
    return jobs;
}

void visit(const Graph& jobs, const string& name, set<string>& seen) {
    if (seen.count(name)) return;
    seen.insert(name);
    const Job& job = jobs.at(name);
    for (const string& parent : job.after) visit(jobs, parent, seen);
    for (const string& child : job.next) visit(jobs, child, seen);
}

void finish(Graph& jobs, queue<string>& ready, const string& name) {
    for (const string& child : jobs.at(name).next) {
        Job& job = jobs.at(child);
        job.after.erase(name);
        if (job.after.empty()) ready.push(child);
    }
}

queue<string> checkGraph(Graph& jobs) {
    queue<string> ready;
    for (const auto& [name, job] : jobs) {
        if (job.command.empty()) throw runtime_error("Нет команды у задачи " + name);
        if (job.after.empty()) ready.push(name);
        for (const string& parent : job.after) {
            if (!jobs.count(parent)) throw runtime_error("Неизвестная задача " + parent);
            jobs.at(parent).next.insert(name);
        }
    }
    bool hasEnd = false;
    for (const auto& [name, job] : jobs) {
        if (job.next.empty()) hasEnd = true;
    }
    if (ready.empty()) throw runtime_error("В графе цикл. Нет стартовых задач");
    if (!hasEnd) throw runtime_error("В графе цикл. Нет завершающих задач");
    set<string> seen;
    visit(jobs, jobs.begin()->first, seen);
    if (seen.size() != jobs.size()) throw runtime_error("Граф состоит из нескольких компонент");
    Graph copy = jobs;
    queue<string> test = ready;
    while (!test.empty()) {
        string name = test.front();
        test.pop();
        finish(copy, test, name);
        copy.erase(name);
    }
    if (!copy.empty()) throw runtime_error("В графе есть цикл");
    return ready;
}

HANDLE startJob(HANDLE group, const string& command) {
    string text = "cmd.exe /d /s /c \"" + command + "\"";
    wstring line(text.size() + 1, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, line.data(), int(line.size())))
        throw runtime_error("Сохраните конфигурацию в UTF-8");
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    PROCESS_INFORMATION p{};
    if (!CreateProcessW(_wgetenv(L"ComSpec"), line.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, nullptr, &info, &p))
        throw runtime_error("Не удалось запустить cmd.exe");
    bool ok = AssignProcessToJobObject(group, p.hProcess) && ResumeThread(p.hThread) != DWORD(-1);
    CloseHandle(p.hThread);
    if (!ok) {
        TerminateProcess(p.hProcess, 1);
        CloseHandle(p.hProcess);
        throw runtime_error("Не удалось добавить процесс в группу или запустить его");
    }
    return p.hProcess;
}

void run(Graph& jobs, queue<string> ready, HANDLE group, Processes& running) {
    while (!ready.empty() || !running.empty()) {
        vector<string> done;
        for (const auto& [name, process] : running) {
            DWORD status = WaitForSingleObject(process, 0);
            if (status == WAIT_TIMEOUT) continue;
            DWORD code;
            if (status != WAIT_OBJECT_0 || !GetExitCodeProcess(process, &code))
                throw runtime_error("Не удалось проверить задачу " + name);
            if (code != 0) throw runtime_error("Задача " + name + " вернула код " + to_string(code));
            done.push_back(name);
        }
        for (const string& name : done) {
            CloseHandle(running.at(name));
            running.erase(name);
            cout << "Готово  " << name << endl;
            finish(jobs, ready, name);
        }
        if (!ready.empty()) {
            string name = ready.front();
            ready.pop();
            cout << "Старт   " << name << endl;
            running[name] = startJob(group, jobs.at(name).command);
        } else if (!running.empty()) {
            Sleep(10);
        }
    }
}

int main(int argc, char* argv[]) {
    UINT oldPage = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
    HANDLE group = CreateJobObjectW(nullptr, nullptr);
    Processes running;
    int result = 0;
    try {
        if (!group) throw runtime_error("Не удалось создать группу процессов");
        string path = argc > 1 ? argv[1] : "jobs.ini";
        Graph jobs = readGraph(path);
        queue<string> ready = checkGraph(jobs);
        run(jobs, ready, group, running);
        cout << "Все задачи выполнены" << endl;
    } catch (const exception& error) {
        if (group) TerminateJobObject(group, 1);
        cerr << "Ошибка. " << error.what() << endl;
        result = 1;
    }
    for (const auto& [name, process] : running) CloseHandle(process);
    if (group) CloseHandle(group);
    SetConsoleOutputCP(oldPage);
    return result;
}
