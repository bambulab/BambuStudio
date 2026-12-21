#include "StudioObjectClipboard.hpp"
#import <AppKit/AppKit.h>

namespace Slic3r::GUI::StudioObjectClipboard {
namespace {
NSString *const object_type = @"com.bambulab.bambustudio.build-plate-objects.v1";

// AppKit reports pasteboard server failures as Objective-C exceptions.
template<class Result, class Operation>
Result with_pasteboard(Result on_failure, Operation operation)
{
    @autoreleasepool {
        @try {
            return operation([NSPasteboard generalPasteboard]);
        } @catch (NSException *exception) {
            if (![exception.name isEqualToString:NSPasteboardCommunicationException])
                @throw;
            return on_failure;
        }
    }
}
}

unsigned long sequence()
{
    return with_pasteboard(0ul, [](NSPasteboard *board) { return [board changeCount]; });
}

bool available()
{
    return with_pasteboard(false, [](NSPasteboard *board) {
        return [board availableTypeFromArray:@[object_type]] != nil;
    });
}

bool write_bytes(const std::vector<unsigned char>& bytes, std::string& error)
{
    if (bytes.empty() || bytes.size() > max_clipboard_bytes) {
        error = "The object data is empty or exceeds the clipboard size limit.";
        return false;
    }
    const bool written = with_pasteboard(false, [&](NSPasteboard *board) {
        NSData *data = [NSData dataWithBytes:bytes.data() length:bytes.size()];
        [board declareTypes:@[object_type] owner:nil];
        return [board setData:data forType:object_type] != NO;
    });
    if (!written)
        error = "Could not write object data to the macOS pasteboard.";
    return written;
}

bool read_bytes(std::vector<unsigned char>& bytes, std::string& error)
{
    const bool read = with_pasteboard(false, [&](NSPasteboard *board) {
        NSData *data = [board dataForType:object_type];
        if (data.length == 0 || data.length > max_clipboard_bytes)
            return false;
        const auto *begin = static_cast<const unsigned char*>(data.bytes);
        bytes.assign(begin, begin + data.length);
        return true;
    });
    if (!read)
        error = "The object data is unavailable or exceeds the clipboard size limit.";
    return read;
}
} // namespace Slic3r::GUI::StudioObjectClipboard
