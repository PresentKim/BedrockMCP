#pragma once

#include <functional>
#include <string>

namespace capture {

// Draws onto the client-area BGRA pixels before scaling; (0,0) is the client origin.
using Painter = std::function<void(unsigned char* bgra, unsigned pitch, int width, int height)>;

struct Options {
    int max_width = 1280; // scale to fit within these, keeping aspect ratio; 0 and 0 = no scaling
    int max_height = 720;
    bool jpeg = false;    // JPEG instead of PNG: several times smaller, slightly lossy
    int quality = 80;     // JPEG quality 1-100
    // Optional region of the client area in client pixels; width or height 0 = the whole client.
    int region_x = 0;
    int region_y = 0;
    int region_width = 0;
    int region_height = 0;
};

struct Result {
    bool ok;
    std::string png;   // encoded image bytes when ok (PNG, or JPEG when Options::jpeg)
    std::string error; // message when not ok
    int width = 0;         // output image size
    int height = 0;
    int client_width = 0;  // game client size the image maps to
    int client_height = 0;
    int region_x = 0;      // client rect the image shows (the whole client without a region)
    int region_y = 0;
    int region_width = 0;
    int region_height = 0;
    std::string mime_type = "image/png";
};


// Capture the game's client area and encode it as PNG, scaled to fit within
// (max_width, max_height) keeping aspect ratio. 0 for both means no scaling.
// The output maps to client coordinates directly: client_x = image_x *
// client_width / width, client_y = image_y * client_height / height.
Result screenshot(int max_width, int max_height, const Painter& paint = {});

// The same with format and region. The image maps to client coordinates as client_x =
// region_x + image_x * region_width / width (and likewise for y). A painter draws on the region.
Result screenshot(const Options& options, const Painter& paint = {});

} // namespace capture
