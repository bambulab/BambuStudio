#pragma once

#include <string>

namespace Slic3r { namespace GUI {

// Address of the product that a search page of the store lists first, or empty when it lists none.
std::string store_product_url(const std::string& search_page);

// Store page of the filament with a color code such as "10501", or the search for that code when the
// product isn't found. Blocks on the network: the store only tells the product's id on its own pages.
std::string find_store_page(const std::string& color_code);

}} // namespace Slic3r::GUI
