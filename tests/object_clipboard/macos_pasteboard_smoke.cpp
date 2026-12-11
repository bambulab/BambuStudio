#include "StudioObjectClipboard.hpp"

#include <iostream>
#include <string_view>

namespace Clipboard = Slic3r::GUI::StudioObjectClipboard;

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "Usage: macos-pasteboard-smoke {write|read|expect-text}\n";
        return 2;
    }

    const std::string_view action = argv[1];
    const std::vector<unsigned char> expected{0x50, 0x4b, 0, 0xff, 3, 0};
    std::vector<unsigned char> actual;
    std::string error;

    if (action == "write") {
        if (Clipboard::write_bytes(expected, error))
            return 0;
        std::cerr << "Could not write the binary payload: " << error << '\n';
    } else if (action == "read") {
        if (!Clipboard::available())
            std::cerr << "The object format was unavailable after the writer exited.\n";
        else if (!Clipboard::read_bytes(actual, error))
            std::cerr << "Could not read the binary payload: " << error << '\n';
        else if (actual != expected)
            std::cerr << "The bytes read did not match the written payload.\n";
        else
            return 0;
    } else if (action == "expect-text") {
        if (!Clipboard::available() && !Clipboard::read_bytes(actual, error))
            return 0;
        std::cerr << "The object format remained accessible after text replaced it.\n";
    } else {
        std::cerr << "Unknown smoke test action: " << action << '\n';
        return 2;
    }

    return 1;
}
