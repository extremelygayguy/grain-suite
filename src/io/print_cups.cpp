#include "io/print_cups.h"

#include <array>
#include <cstdio>
#include <sstream>

namespace grain {

namespace {

// Run a command, capture stdout+stderr. Returns "" on spawn failure.
std::string run(const std::string& cmd) {
    std::string out;
    FILE* p = popen((cmd + " 2>&1").c_str(), "r");
    if (!p) return out;
    std::array<char, 4096> buf;
    size_t n;
    while ((n = std::fread(buf.data(), 1, buf.size(), p)) > 0)
        out.append(buf.data(), n);
    pclose(p);
    return out;
}

// Single-quote a shell argument (POSIX): wrap in '...', escaping any '.
std::string sq(const std::string& s) {
    std::string r = "'";
    for (char c : s) {
        if (c == '\'') r += "'\\''";
        else r += c;
    }
    r += "'";
    return r;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

} // namespace

const PrintOption* PrinterCaps::find(const std::string& key) const {
    for (const PrintOption& o : options)
        if (o.key == key) return &o;
    return nullptr;
}

std::vector<PrinterInfo> listPrinters() {
    std::vector<PrinterInfo> out;
    std::string dflt;
    {
        const std::string d = run("lpstat -d");
        const size_t i = d.find(": ");
        if (i != std::string::npos) dflt = trim(d.substr(i + 2));
    }
    std::istringstream ss(run("lpstat -p"));
    std::string line;
    while (std::getline(ss, line)) {
        // "printer NAME is idle.  enabled since ..."
        if (line.rfind("printer ", 0) != 0) continue;
        std::istringstream ls(line);
        std::string kw, name, is, state;
        ls >> kw >> name >> is >> state;
        if (!state.empty() && state.back() == '.') state.pop_back();
        PrinterInfo pi;
        pi.name = name;
        pi.state = state;
        pi.isDefault = (name == dflt);
        out.push_back(std::move(pi));
    }
    // Best-effort state reasons (offline / toner) per queue.
    for (PrinterInfo& pi : out) {
        const std::string r = run("lpstat -l -p " + sq(pi.name));
        const size_t i = r.find("reasons");
        (void)i; // lpstat phrasing varies; reasons stay optional
    }
    return out;
}

PrinterCaps queryPrinterCaps(const std::string& queue) {
    PrinterCaps caps;
    std::istringstream ss(run("lpoptions -p " + sq(queue) + " -l"));
    std::string line;
    while (std::getline(ss, line)) {
        // "Key/Label: c1 c2 *default c3"
        const size_t slash = line.find('/');
        const size_t colon = line.find(':');
        if (slash == std::string::npos || colon == std::string::npos ||
            slash > colon)
            continue;
        PrintOption o;
        o.key = trim(line.substr(0, slash));
        o.label = trim(line.substr(slash + 1, colon - slash - 1));
        std::istringstream vs(line.substr(colon + 1));
        std::string tok;
        while (vs >> tok) {
            if (!tok.empty() && tok[0] == '*') {
                tok = tok.substr(1);
                o.dflt = tok;
            }
            o.choices.push_back(tok);
        }
        if (!o.key.empty()) caps.options.push_back(std::move(o));
    }
    return caps;
}

bool submitPrintJob(
    const std::string& queue, const std::string& filePath,
    const std::vector<std::pair<std::string, std::string>>& opts,
    std::string& outMsg) {
    std::string cmd = "lp -d " + sq(queue);
    for (const auto& kv : opts)
        cmd += " -o " + sq(kv.first + "=" + kv.second);
    cmd += " " + sq(filePath);
    const std::string result = trim(run(cmd));
    outMsg = result;
    // Success looks like: "request id is Brother_..._series-123 (1 file(s))".
    return result.find("request id is") != std::string::npos;
}

} // namespace grain
