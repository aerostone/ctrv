#include "ctrv/clipboard.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

namespace ctrv {
namespace {

std::string uri_escape(const std::string& path) {
    static const char hex[] = {'0','1','2','3','4','5','6','7',
                               '8','9','A','B','C','D','E','F','\0'};
    std::string out = "file://";
    for (unsigned char c : path) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

bool uri_unescape(const std::string& input, std::string& path) {
    if (input.rfind("file://", 0) != 0) return false;
    std::string value = input.substr(7);
    if (value.rfind("localhost/", 0) == 0) value.erase(0, 9);
    if (value.empty() || value[0] != '/') return false;
    path.clear();
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%') {
            if (i + 2 >= value.size()) return false;
            auto digit = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return -1;
            };
            const int hi = digit(value[i + 1]);
            const int lo = digit(value[i + 2]);
            if (hi < 0 || lo < 0 || (hi == 0 && lo == 0)) return false;
            path.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
        } else {
            path.push_back(value[i]);
        }
    }
    return true;
}

} // namespace

struct Clipboard::Impl {
    Display* display = nullptr;
    Window window = 0;
    Atom clipboard = None;
    Atom targets = None;
    Atom utf8 = None;
    Atom text_plain = None;
    Atom uri_list = None;
    Atom property = None;
    int fixes_event_base = 0;
    std::string owned_text;
    std::string owned_uris;
    bool own_text = false;
    bool own_files = false;
    Window observed_owner = None;
    Window pending_owner = None;
    bool waiting_for_selection = false;
    bool waiting_for_targets = false;
    Atom requested_target = None;

    void serve_request(const XSelectionRequestEvent& request) {
        XSelectionEvent response{};
        response.type = SelectionNotify;
        response.display = request.display;
        response.requestor = request.requestor;
        response.selection = request.selection;
        response.target = request.target;
        response.time = request.time;
        response.property = None;

        const Atom destination = request.property == None ? request.target : request.property;
        if (request.selection == clipboard && request.target == targets) {
            Atom supported[5];
            int count = 0;
            supported[count++] = targets;
            if (own_text) {
                supported[count++] = XA_STRING;
                supported[count++] = utf8;
                supported[count++] = text_plain;
            }
            if (own_files) supported[count++] = uri_list;
            XChangeProperty(display, request.requestor, destination, XA_ATOM, 32,
                            PropModeReplace, reinterpret_cast<unsigned char*>(supported), count);
            response.property = destination;
        } else if (own_files && request.target == uri_list) {
            XChangeProperty(display, request.requestor, destination, uri_list, 8,
                            PropModeReplace,
                            reinterpret_cast<const unsigned char*>(owned_uris.data()),
                            static_cast<int>(owned_uris.size()));
            response.property = destination;
        } else if (own_text && (request.target == utf8 || request.target == text_plain ||
                                request.target == XA_STRING)) {
            const Atom type = request.target == XA_STRING ? XA_STRING : utf8;
            XChangeProperty(display, request.requestor, destination, type, 8,
                            PropModeReplace,
                            reinterpret_cast<const unsigned char*>(owned_text.data()),
                            static_cast<int>(owned_text.size()));
            response.property = destination;
        }
        XSendEvent(display, request.requestor, False, 0,
                   reinterpret_cast<XEvent*>(&response));
        XFlush(display);
    }

    bool read_selection(ClipboardContent& content) {
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long count = 0;
        unsigned long after = 0;
        unsigned char* value = nullptr;
        if (XGetWindowProperty(display, window, property, 0, 16 * 1024 * 1024,
                               True, AnyPropertyType, &actual_type, &actual_format,
                               &count, &after, &value) != Success || !value || after != 0) {
            if (value) XFree(value);
            return false;
        }

        bool ok = true;
        if (requested_target == uri_list && actual_type == uri_list && actual_format == 8) {
            content.kind = ClipboardContent::Kind::Files;
            const std::string data(reinterpret_cast<char*>(value), count);
            std::size_t start = 0;
            while (start < data.size()) {
                const auto end = data.find('\n', start);
                std::string line = data.substr(start, end == std::string::npos ? end : end - start);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty() && line[0] != '#') {
                    std::string path;
                    if (!uri_unescape(line, path)) { ok = false; break; }
                    content.files.push_back(std::move(path));
                }
                if (end == std::string::npos) break;
                start = end + 1;
            }
            ok = ok && !content.files.empty();
        } else if ((requested_target == utf8 || requested_target == text_plain ||
                    requested_target == XA_STRING) && actual_format == 8) {
            content.kind = ClipboardContent::Kind::Text;
            content.text.assign(reinterpret_cast<char*>(value), count);
            ok = actual_type == requested_target ||
                 (requested_target == text_plain && actual_type == utf8);
        } else {
            ok = false;
        }
        XFree(value);
        return ok;
    }
};

Clipboard::Clipboard() : impl_(new Impl) {}
Clipboard::~Clipboard() {
    if (impl_) {
        if (impl_->display) XCloseDisplay(impl_->display);
        delete impl_;
    }
}

bool Clipboard::open(std::string& error) {
    if (impl_->display) return true;
    impl_->display = XOpenDisplay(nullptr);
    if (!impl_->display) {
        error = "Cannot connect to X11 display; run inside an X11 desktop session";
        return false;
    }

    int event_base = 0;
    int error_base = 0;
    int major = XFIXES_MAJOR;
    int minor = XFIXES_MINOR;
    if (!XFixesQueryExtension(impl_->display, &event_base, &error_base) ||
        !XFixesQueryVersion(impl_->display, &major, &minor)) {
        error = "XFixes extension is required to monitor clipboard changes";
        XCloseDisplay(impl_->display);
        impl_->display = nullptr;
        return false;
    }
    impl_->fixes_event_base = event_base;

    const int screen = DefaultScreen(impl_->display);
    impl_->window = XCreateSimpleWindow(impl_->display, RootWindow(impl_->display, screen),
                                        0, 0, 1, 1, 0, 0, 0);
    impl_->clipboard = XInternAtom(impl_->display, "CLIPBOARD", False);
    impl_->targets = XInternAtom(impl_->display, "TARGETS", False);
    impl_->utf8 = XInternAtom(impl_->display, "UTF8_STRING", False);
    impl_->text_plain = XInternAtom(impl_->display, "text/plain;charset=utf-8", False);
    impl_->uri_list = XInternAtom(impl_->display, "text/uri-list", False);
    impl_->property = XInternAtom(impl_->display, "CTRV_SELECTION", False);
    XFixesSelectSelectionInput(impl_->display, impl_->window, impl_->clipboard,
                              XFixesSetSelectionOwnerNotifyMask);
    impl_->observed_owner = XGetSelectionOwner(impl_->display, impl_->clipboard);
    XFlush(impl_->display);
    return true;
}

void Clipboard::poll(const ChangeHandler& on_change) {
    if (!impl_->display) return;
    while (XPending(impl_->display)) {
        XEvent event{};
        XNextEvent(impl_->display, &event);
        if (event.type == SelectionRequest) {
            impl_->serve_request(event.xselectionrequest);
        } else if (event.type == SelectionNotify && impl_->waiting_for_selection &&
                   event.xselection.selection == impl_->clipboard) {
            if (XGetSelectionOwner(impl_->display, impl_->clipboard) != impl_->pending_owner) {
                impl_->waiting_for_selection = false;
                impl_->waiting_for_targets = false;
                continue;
            }
            if (event.xselection.property == None) {
                impl_->waiting_for_selection = false;
                impl_->waiting_for_targets = false;
                continue;
            }
            if (impl_->waiting_for_targets) {
                Atom actual_type = None;
                int actual_format = 0;
                unsigned long count = 0;
                unsigned long after = 0;
                unsigned char* value = nullptr;
                const int status = XGetWindowProperty(impl_->display, impl_->window,
                    impl_->property, 0, 1024, True, XA_ATOM, &actual_type, &actual_format,
                    &count, &after, &value);
                Atom chosen = None;
                if (status == Success && value && actual_format == 32 && after == 0) {
                    const auto* available = reinterpret_cast<const Atom*>(value);
                    auto has = [&](Atom atom) {
                        return std::find(available, available + count, atom) != available + count;
                    };
                    if (has(impl_->uri_list)) chosen = impl_->uri_list;
                    else if (has(impl_->utf8)) chosen = impl_->utf8;
                    else if (has(impl_->text_plain)) chosen = impl_->text_plain;
                    else if (has(XA_STRING)) chosen = XA_STRING;
                }
                if (value) XFree(value);
                impl_->waiting_for_targets = false;
                if (chosen == None) {
                    impl_->waiting_for_selection = false;
                } else {
                    impl_->requested_target = chosen;
                    XConvertSelection(impl_->display, impl_->clipboard, chosen,
                                      impl_->property, impl_->window, CurrentTime);
                    XFlush(impl_->display);
                }
            } else {
                impl_->waiting_for_selection = false;
                ClipboardContent content;
                if (impl_->read_selection(content) && on_change) on_change(content);
                impl_->requested_target = None;
            }
        } else if (event.type == SelectionClear && event.xselectionclear.selection == impl_->clipboard) {
            impl_->own_text = false;
            impl_->own_files = false;
        } else if (event.type == impl_->fixes_event_base + XFixesSelectionNotify) {
            const auto* changed = reinterpret_cast<const XFixesSelectionNotifyEvent*>(&event);
            if (changed->selection == impl_->clipboard && changed->owner != impl_->window &&
                changed->owner != impl_->observed_owner) {
                impl_->observed_owner = changed->owner;
                impl_->pending_owner = changed->owner;
                impl_->waiting_for_selection = true;
                impl_->waiting_for_targets = true;
                XConvertSelection(impl_->display, impl_->clipboard, impl_->targets,
                                  impl_->property, impl_->window, changed->selection_timestamp);
                XFlush(impl_->display);
            }
        }
    }
}

bool Clipboard::set_text(const std::string& text, std::string& error) {
    if (!impl_->display && !open(error)) return false;
    impl_->owned_text = text;
    impl_->owned_uris.clear();
    impl_->own_text = true;
    impl_->own_files = false;
    XSetSelectionOwner(impl_->display, impl_->clipboard, impl_->window, CurrentTime);
    XFlush(impl_->display);
    if (XGetSelectionOwner(impl_->display, impl_->clipboard) != impl_->window) {
        error = "Could not take X11 clipboard ownership";
        return false;
    }
    impl_->observed_owner = impl_->window;
    return true;
}

bool Clipboard::set_files(const std::vector<std::string>& paths, std::string& error) {
    if (!impl_->display && !open(error)) return false;
    if (paths.empty()) {
        error = "File clipboard list is empty";
        return false;
    }
    impl_->owned_uris.clear();
    for (const auto& path : paths) {
        if (path.empty() || path[0] != '/') {
            error = "X11 file clipboard paths must be absolute";
            return false;
        }
        impl_->owned_uris += uri_escape(path) + "\r\n";
    }
    impl_->owned_text.clear();
    impl_->own_files = true;
    impl_->own_text = false;
    XSetSelectionOwner(impl_->display, impl_->clipboard, impl_->window, CurrentTime);
    XFlush(impl_->display);
    if (XGetSelectionOwner(impl_->display, impl_->clipboard) != impl_->window) {
        error = "Could not take X11 clipboard ownership";
        return false;
    }
    impl_->observed_owner = impl_->window;
    return true;
}

} // namespace ctrv
