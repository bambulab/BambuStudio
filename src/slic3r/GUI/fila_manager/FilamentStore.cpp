#include "FilamentStore.h"

#include <map>
#include <mutex>
#include <regex>

#include "libslic3r/Log.hpp"
#include "slic3r/Utils/Http.hpp"

namespace Slic3r { namespace GUI {

namespace {

// Redirects to the store of the user's region.
const std::string STORE = "https://store.bambulab.com";

} // namespace

std::string store_product_url(const std::string& search_page)
{
    static const std::regex link("/products/([a-z0-9-]+)\\?id=[0-9]+");
    std::string             first;
    for (std::sregex_iterator it(search_page.begin(), search_page.end(), link), end; it != end; ++it) {
        // A color can also be part of a bundle, such as "pla-matte-pack-sale".
        if ((*it)[1].str().find("-pack") == std::string::npos) return STORE + it->str();
        if (first.empty()) first = STORE + it->str();
    }
    return first;
}

std::string find_store_page(const std::string& color_code)
{
    // The store refuses many requests in a row, so each color is looked up once.
    static std::mutex                         mutex;
    static std::map<std::string, std::string> known;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (auto it = known.find(color_code); it != known.end()) return it->second;
    }

    const std::string search = STORE + "/collections/bambu-lab-3d-printer-filament?q=" + color_code;
    std::string       product;
    Http::get(search)
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([&product](std::string body, unsigned) { product = store_product_url(body); })
        .on_error([&color_code](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "[FilamentPlan] can't look up " << color_code << " in the store: " << status << " " << error;
        })
        .perform_sync();
    if (product.empty()) return search;

    std::lock_guard<std::mutex> lock(mutex);
    return known[color_code] = product;
}

}} // namespace Slic3r::GUI
