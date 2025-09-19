#include <algorithm>
#include <cctype>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string_view>
#include <utility>

struct AddressMapping {
    std::string listen_ip;
    unsigned short listen_port;
    std::string server_ip;
    unsigned short server_port;
};

// e.g. "0.0.0.0:8080:127.0.0.1:1337" -> {"0.0.0.0", 8080, "127.0.0.1", 1337}
std::pair<AddressMapping, bool> parse(std::string_view arg) {
    AddressMapping result;
    if (std::any_of(arg.begin(), arg.end(), [](unsigned char ch){ return std::isspace(ch); })) {
        // Some scanf conversion specifiers consume leading whitespace, so we need to check for
        // whitespace here since we want to forbid it.
        return {result, false};
    }
    // These are offsets into `arg`.
    int end_listen_ip;
    int begin_server_ip;
    int end_server_ip;
    int end;
    #define BYTE   "%*hhu"
    #define IP     BYTE "." BYTE "." BYTE "." BYTE
    #define PORT   "%hu"
    #define FORMAT IP "%n" ":" PORT ":" "%n" IP "%n" ":" PORT "%n"
    const int count = std::sscanf(arg.data(), FORMAT,
        &end_listen_ip, &result.listen_port, &begin_server_ip, &end_server_ip, &result.server_port, &end); 
    #undef FORMAT
    #undef PORT
    #undef IP
    #undef BYTE

    if (count != 2 || end != int(arg.size())) {
        // parse failure or trailing input
        return {result, false};
    }
    result.listen_ip.assign(arg.data(), arg.data() + end_listen_ip);
    result.server_ip.assign(arg.data() + begin_server_ip, arg.data() + end_server_ip);
    return {result, true};
}

int main(int /*argc*/, char* argv[]) {
    for (const char *const *arg = argv + 1; *arg; ++arg) {
        const auto [parsed, ok] = parse(*arg);
        if (!ok) {
            std::cout << "bad\n";
        } else {
            std::cout << parsed.listen_ip << ':' << parsed.listen_port << ':' << parsed.server_ip << ':' << parsed.server_port << '\n';
        }
    }
}
