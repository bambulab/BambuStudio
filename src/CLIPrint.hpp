#pragma once

#include "slic3r/Utils/bambu_networking.hpp"
#include <string>

namespace Slic3r::CLIPrint {
struct Request {
    std::string file;
    std::string printer;
    std::string slot;
    bool confirm = false;
    std::string loaded_rgba;
    int remaining_grams = -1;
};

using Submit = std::function<void(BBL::PrintParams &)>;
std::string run(const Request &request, const Submit &submit);
std::string select_device(const std::string &devices, const std::string &name);
void check_cloud();
void submit_cloud(BBL::PrintParams &job);
}
