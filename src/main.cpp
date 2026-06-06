#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/xcb_icccm.h>
#include <xcb/xcb_keysyms.h>
#include <xcb/render.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>
#include <unistd.h>
#endif

static constexpr int WORKSPACES = 4;
static constexpr int GAP = 18;
static constexpr int BORDER = 4;

#ifdef _WIN32
static constexpr uint32_t MOD = MOD_WIN;
#else
static constexpr uint32_t MOD = XCB_MOD_MASK_4;
#endif

#ifdef _WIN32
using WindowHandle = HWND;
#else
using WindowHandle = xcb_window_t;
#endif

struct WindowState {
    WindowHandle id{};
#ifdef _WIN32
    bool floating = false;
    bool focused = false;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
#else
    xcb_pixmap_t pixmap = XCB_NONE;
    xcb_render_picture_t picture = XCB_NONE;
    bool mapped = false;
    bool floating = false;
    bool focused = false;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
#endif
};

class Compositor {
public:
    Compositor() = default;
    ~Compositor() { cleanup(); }

    bool init() {
#ifdef _WIN32
        if (!registerHotkeys()) {
            std::cerr << "Failed to register hotkeys." << std::endl;
            return false;
        }
        if (!SetTimer(nullptr, TIMER_ID, 1000, nullptr)) {
            std::cerr << "Failed to create update timer." << std::endl;
            return false;
        }
        updateWindowList();
        redraw();
#else
        conn = xcb_connect(nullptr, nullptr);
        if (!conn || xcb_connection_has_error(conn)) {
            std::cerr << "Failed to connect to X server" << std::endl;
            return false;
        }

        const xcb_setup_t *setup = xcb_get_setup(conn);
        xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
        screen = iter.data;
        root = screen->root;
        root_depth = screen->root_depth;
        root_visual = screen->root_visual;
        keysyms = xcb_key_symbols_alloc(conn);

        if (!queryExtensions())
            return false;

        if (!redirectSubwindows())
            return false;

        root_picture = createRenderPicture(root);
        if (!root_picture) {
            std::cerr << "Failed to create root render picture" << std::endl;
            return false;
        }

        if (!grabKeybinds())
            return false;
#endif
        return true;
    }

    void run() {
#ifdef _WIN32
        MSG msg;
        while (GetMessage(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_HOTKEY) {
                handleHotKey(static_cast<int>(msg.wParam));
            } else if (msg.message == WM_TIMER && msg.wParam == TIMER_ID) {
                updateWindowList();
                redraw();
            }
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
#else
        dirty = true;
        while (true) {
            pollEvents(16);
            if (dirty) {
                redraw();
                dirty = false;
            }
        }
#endif
    }

private:
#ifdef _WIN32
    static constexpr int TIMER_ID = 1;
    std::map<HWND, WindowState> windows;
    std::array<std::vector<HWND>, WORKSPACES> workspace_windows;
    bool dirty = false;
    int active_workspace = 0;
    int layout_mode = 0;

    static BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lParam) {
        auto *found = reinterpret_cast<std::vector<HWND> *>(lParam);
        if (!IsWindowVisible(hwnd))
            return TRUE;
        if (GetWindow(hwnd, GW_OWNER) != nullptr)
            return TRUE;
        LONG_PTR styles = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
        if (styles & WS_EX_TOOLWINDOW)
            return TRUE;
        if (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CHILD)
            return TRUE;
        found->push_back(hwnd);
        return TRUE;
    }

    bool shouldManage(HWND hwnd) {
        if (!IsWindowVisible(hwnd))
            return false;
        if (GetWindow(hwnd, GW_OWNER) != nullptr)
            return false;
        LONG_PTR styles = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
        if (styles & WS_EX_TOOLWINDOW)
            return false;
        if (!(GetWindowLongPtr(hwnd, GWL_STYLE) & WS_VISIBLE))
            return false;
        return true;
    }

    void updateWindowList() {
        std::vector<HWND> found;
        EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&found));

        for (HWND hwnd : found) {
            if (!windows.count(hwnd)) {
                addWindow(hwnd);
            }
        }

        for (auto it = windows.begin(); it != windows.end();) {
            if (!IsWindow(it->first)) {
                removeWindow(it->first);
                it = windows.begin();
                continue;
            }
            ++it;
        }
    }

    void addWindow(HWND hwnd) {
        if (!shouldManage(hwnd))
            return;

        WindowState state;
        state.id = hwnd;
        windows[hwnd] = state;
        workspace_windows[active_workspace].push_back(hwnd);
        focusWindow(hwnd);
    }

    void removeWindow(HWND hwnd) {
        windows.erase(hwnd);
        for (auto &ws : workspace_windows) {
            ws.erase(std::remove(ws.begin(), ws.end(), hwnd), ws.end());
        }
    }

    void focusWindow(HWND hwnd) {
        if (!IsWindow(hwnd))
            return;
        SetForegroundWindow(hwnd);
        SetActiveWindow(hwnd);
        for (auto &entry : windows) {
            entry.second.focused = (entry.first == hwnd);
        }
        dirty = true;
    }

    HWND focusedWindow() const {
        HWND foreground = GetForegroundWindow();
        if (foreground && windows.count(foreground))
            return foreground;
        const auto &ws = workspace_windows[active_workspace];
        if (!ws.empty())
            return ws.front();
        return nullptr;
    }

    void focusNextWindow() {
        auto &ws = workspace_windows[active_workspace];
        if (ws.empty())
            return;
        HWND current = focusedWindow();
        auto it = std::find(ws.begin(), ws.end(), current);
        if (it == ws.end() || ++it == ws.end())
            it = ws.begin();
        focusWindow(*it);
    }

    void focusPrevWindow() {
        auto &ws = workspace_windows[active_workspace];
        if (ws.empty())
            return;
        HWND current = focusedWindow();
        auto it = std::find(ws.begin(), ws.end(), current);
        if (it == ws.begin() || it == ws.end())
            it = ws.end();
        --it;
        focusWindow(*it);
    }

    void swapFocusedWindow(bool up) {
        auto &ws = workspace_windows[active_workspace];
        if (ws.size() < 2)
            return;
        HWND current = focusedWindow();
        auto it = std::find(ws.begin(), ws.end(), current);
        if (it == ws.end())
            return;
        int index = static_cast<int>(std::distance(ws.begin(), it));
        int target = (index + (up ? -1 : 1) + static_cast<int>(ws.size())) % static_cast<int>(ws.size());
        std::swap(ws[index], ws[target]);
        dirty = true;
    }

    void toggleLayout() {
        layout_mode = 1 - layout_mode;
        dirty = true;
    }

    void gotoWorkspace(int idx) {
        if (idx < 0 || idx >= WORKSPACES || idx == active_workspace)
            return;
        hideWorkspace(active_workspace);
        active_workspace = idx;
        showWorkspace(active_workspace);
        if (!workspace_windows[active_workspace].empty())
            focusWindow(workspace_windows[active_workspace].front());
        dirty = true;
    }

    void hideWorkspace(int idx) {
        for (HWND hwnd : workspace_windows[idx]) {
            if (IsWindow(hwnd))
                ShowWindow(hwnd, SW_HIDE);
        }
    }

    void showWorkspace(int idx) {
        for (HWND hwnd : workspace_windows[idx]) {
            if (IsWindow(hwnd))
                ShowWindow(hwnd, SW_SHOWNA);
        }
    }

    void killFocusedWindow() {
        HWND hwnd = focusedWindow();
        if (!hwnd)
            return;
        PostMessage(hwnd, WM_CLOSE, 0, 0);
    }

    void spawnTerminal() {
        ShellExecuteW(nullptr, L"open", L"cmd.exe", nullptr, nullptr, SW_SHOWDEFAULT);
    }

    void redraw() {
        layoutWorkspace();
    }

    void layoutWorkspace() {
        const auto &ws = workspace_windows[active_workspace];
        if (ws.empty())
            return;
        int screen_w = GetSystemMetrics(SM_CXSCREEN);
        int screen_h = GetSystemMetrics(SM_CYSCREEN);
        if (layout_mode == 1 || ws.size() == 1) {
            int x = GAP;
            int y = GAP;
            int w = screen_w - 2 * GAP;
            int h = screen_h - 2 * GAP;
            for (HWND hwnd : ws)
                configureWindow(hwnd, x, y, w, h);
            return;
        }
        int master_width = (screen_w - 3 * GAP) / 2;
        int stack_width = screen_w - master_width - 3 * GAP;
        int master_height = screen_h - 2 * GAP;
        for (size_t i = 0; i < ws.size(); ++i) {
            HWND hwnd = ws[i];
            if (i == 0) {
                configureWindow(hwnd, GAP, GAP, master_width, master_height);
            } else {
                int height = (screen_h - static_cast<int>(ws.size() - 1) * GAP) / static_cast<int>(ws.size() - 1);
                int x = master_width + 2 * GAP;
                int y = GAP + static_cast<int>(i - 1) * (height + GAP);
                configureWindow(hwnd, x, y, stack_width, height);
            }
        }
    }

    void configureWindow(HWND hwnd, int x, int y, int width, int height) {
        if (!IsWindow(hwnd))
            return;
        SetWindowPos(hwnd, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    bool registerHotkeys() {
        struct Hotkey { int id; UINT modifiers; UINT vkey; };
        std::array<Hotkey, 11> keys = {
            Hotkey{1, MOD_WIN, VK_RETURN},
            Hotkey{2, MOD_WIN, 'Q'},
            Hotkey{3, MOD_WIN, VK_SPACE},
            Hotkey{4, MOD_WIN, 'H'},
            Hotkey{5, MOD_WIN, 'L'},
            Hotkey{6, MOD_WIN, 'J'},
            Hotkey{7, MOD_WIN, 'K'},
            Hotkey{8, MOD_WIN, '1'},
            Hotkey{9, MOD_WIN, '2'},
            Hotkey{10, MOD_WIN, '3'},
            Hotkey{11, MOD_WIN, '4'}
        };
        for (auto &key : keys) {
            if (!RegisterHotKey(nullptr, key.id, key.modifiers, key.vkey)) {
                std::cerr << "Hotkey registration failed: " << key.id << std::endl;
                return false;
            }
        }
        return true;
    }

    void handleHotKey(int id) {
        switch (id) {
            case 1: spawnTerminal(); break;
            case 2: killFocusedWindow(); break;
            case 3: toggleLayout(); break;
            case 4: focusPrevWindow(); break;
            case 5: focusNextWindow(); break;
            case 6: swapFocusedWindow(false); break;
            case 7: swapFocusedWindow(true); break;
            case 8: gotoWorkspace(0); break;
            case 9: gotoWorkspace(1); break;
            case 10: gotoWorkspace(2); break;
            case 11: gotoWorkspace(3); break;
        }
        if (dirty)
            redraw();
    }

    void cleanup() {
        KillTimer(nullptr, TIMER_ID);
        for (int id = 1; id <= 11; ++id)
            UnregisterHotKey(nullptr, id);
    }
#else
    xcb_connection_t *conn = nullptr;
    xcb_screen_t *screen = nullptr;
    xcb_window_t root = XCB_NONE;
    uint8_t root_depth = 0;
    xcb_visualid_t root_visual = 0;
    xcb_render_picture_t root_picture = XCB_NONE;
    xcb_key_symbols_t *keysyms = nullptr;
    bool dirty = false;
    int active_workspace = 0;
    int layout_mode = 0; // 0 = master-stack, 1 = monocle

    std::map<xcb_window_t, WindowState> windows;
    std::array<std::vector<xcb_window_t>, WORKSPACES> workspace_windows;
    std::map<std::string, xcb_atom_t> atom_cache;

    bool queryExtensions() {
        xcb_query_extension_reply_t *composite_reply = xcb_get_extension_data(conn, &xcb_composite_id);
        if (!composite_reply || !composite_reply->present) {
            std::cerr << "XComposite extension not available" << std::endl;
            return false;
        }

        xcb_query_extension_reply_t *render_reply = xcb_get_extension_data(conn, &xcb_render_id);
        if (!render_reply || !render_reply->present) {
            std::cerr << "XRender extension not available" << std::endl;
            return false;
        }

        xcb_query_extension_reply_t *damage_reply = xcb_get_extension_data(conn, &xcb_damage_id);
        if (!damage_reply || !damage_reply->present) {
            std::cerr << "XDamage extension not available" << std::endl;
            return false;
        }

        return true;
    }

    bool redirectSubwindows() {
        xcb_void_cookie_t cookie = xcb_composite_redirect_subwindows_checked(conn, root, XCB_COMPOSITE_REDIRECT_MANUAL);
        xcb_generic_error_t *error = xcb_request_check(conn, cookie);
        if (error) {
            std::cerr << "Could not redirect subwindows; another WM or compositor may be active" << std::endl;
            free(error);
            return false;
        }

        uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_KEY_PRESS;
        xcb_change_window_attributes(conn, root, XCB_CW_EVENT_MASK, &mask);
        xcb_flush(conn);
        return true;
    }

    xcb_render_picture_t createRenderPicture(xcb_drawable_t drawable) {
        xcb_render_pictforminfo_t *format = xcb_render_find_visual_format(conn, root_visual);
        if (!format)
            return XCB_NONE;

        xcb_render_picture_t picture = xcb_generate_id(conn);
        uint32_t values[] = { XCB_RENDER_REPEAT_NONE };
        xcb_render_create_picture(conn, picture, drawable, format->id, XCB_RENDER_CP_REPEAT, values);
        xcb_flush(conn);
        return picture;
    }

    xcb_atom_t getAtom(const std::string &name) {
        auto it = atom_cache.find(name);
        if (it != atom_cache.end())
            return it->second;

        xcb_intern_atom_cookie_t cookie = xcb_intern_atom(conn, 0, static_cast<uint16_t>(name.size()), name.c_str());
        xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn, cookie, nullptr);
        if (!reply)
            return XCB_ATOM_NONE;

        xcb_atom_t atom = reply->atom;
        atom_cache[name] = atom;
        free(reply);
        return atom;
    }

    bool grabKeybinds() {
        struct KeyCombo { xcb_keysym_t sym; uint16_t modifiers; };
        std::array<KeyCombo, 7> binds = {
            KeyCombo{XCB_KEY_SYM_Return, MOD},
            KeyCombo{XCB_KEY_SYM_q, MOD},
            KeyCombo{XCB_KEY_SYM_space, MOD},
            KeyCombo{XCB_KEY_SYM_h, MOD},
            KeyCombo{XCB_KEY_SYM_l, MOD},
            KeyCombo{XCB_KEY_SYM_j, MOD},
            KeyCombo{XCB_KEY_SYM_k, MOD}
        };

        for (auto &bind : binds) {
            xcb_keycode_t *keycodes = xcb_key_symbols_get_keycode(keysyms, bind.sym);
            if (!keycodes)
                continue;
            for (int i = 0; keycodes[i]; ++i) {
                xcb_grab_key(conn, 1, root, bind.modifiers, keycodes[i], XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                xcb_grab_key(conn, 1, root, bind.modifiers | XCB_MOD_MASK_LOCK, keycodes[i], XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
            }
            free(keycodes);
        }

        for (int idx = 0; idx < WORKSPACES; ++idx) {
            xcb_keycode_t *codes = xcb_key_symbols_get_keycode(keysyms, XCB_KEY_SYM_1 + idx);
            if (!codes)
                continue;
            for (int i = 0; codes[i]; ++i) {
                xcb_grab_key(conn, 1, root, MOD, codes[i], XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                xcb_grab_key(conn, 1, root, MOD | XCB_MOD_MASK_LOCK, codes[i], XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
            }
            free(codes);
        }

        xcb_flush(conn);
        return true;
    }

    bool shouldManage(xcb_window_t win) {
        xcb_get_window_attributes_cookie_t acookie = xcb_get_window_attributes(conn, win);
        xcb_get_window_attributes_reply_t *attrib = xcb_get_window_attributes_reply(conn, acookie, nullptr);
        if (!attrib)
            return false;

        bool ignore = attrib->override_redirect;
        free(attrib);
        if (ignore)
            return false;

        xcb_atom_t type = getWindowType(win);
        if (type == XCB_ATOM_NONE)
            return true;

        xcb_atom_t normal = getAtom("_NET_WM_WINDOW_TYPE_NORMAL");
        xcb_atom_t dialog = getAtom("_NET_WM_WINDOW_TYPE_DIALOG");
        xcb_atom_t utility = getAtom("_NET_WM_WINDOW_TYPE_UTILITY");
        xcb_atom_t splash = getAtom("_NET_WM_WINDOW_TYPE_SPLASH");
        xcb_atom_t toolbar = getAtom("_NET_WM_WINDOW_TYPE_TOOLBAR");
        xcb_atom_t menu = getAtom("_NET_WM_WINDOW_TYPE_MENU");
        xcb_atom_t dropdown = getAtom("_NET_WM_WINDOW_TYPE_DROPDOWN_MENU");
        xcb_atom_t popup = getAtom("_NET_WM_WINDOW_TYPE_POPUP_MENU");

        if (type == normal)
            return true;
        if (type == dialog || type == utility || type == splash || type == toolbar || type == menu || type == dropdown || type == popup)
            return true;

        return false;
    }

    xcb_atom_t getWindowType(xcb_window_t window) {
        xcb_atom_t atom = getAtom("_NET_WM_WINDOW_TYPE");
        if (atom == XCB_ATOM_NONE)
            return XCB_ATOM_NONE;

        xcb_get_property_cookie_t cookie = xcb_get_property(conn, 0, window, atom, XCB_ATOM_ATOM, 0, 32);
        xcb_get_property_reply_t *reply = xcb_get_property_reply(conn, cookie, nullptr);
        if (!reply)
            return XCB_ATOM_NONE;

        xcb_atom_t type = XCB_ATOM_NONE;
        if (xcb_get_property_value_length(reply) >= sizeof(xcb_atom_t)) {
            type = *reinterpret_cast<xcb_atom_t *>(xcb_get_property_value(reply));
        }
        free(reply);
        return type;
    }

    void manageWindow(xcb_window_t win) {
        if (windows.count(win))
            return;

        WindowState state;
        state.id = win;
        state.mapped = true;
        xcb_atom_t type = getWindowType(win);
        xcb_atom_t dialog = getAtom("_NET_WM_WINDOW_TYPE_DIALOG");
        xcb_atom_t utility = getAtom("_NET_WM_WINDOW_TYPE_UTILITY");
        xcb_atom_t splash = getAtom("_NET_WM_WINDOW_TYPE_SPLASH");
        xcb_atom_t toolbar = getAtom("_NET_WM_WINDOW_TYPE_TOOLBAR");
        xcb_atom_t menu = getAtom("_NET_WM_WINDOW_TYPE_MENU");
        xcb_atom_t dropdown = getAtom("_NET_WM_WINDOW_TYPE_DROPDOWN_MENU");
        xcb_atom_t popup = getAtom("_NET_WM_WINDOW_TYPE_POPUP_MENU");
        state.floating = (type == dialog || type == utility || type == splash || type == toolbar || type == menu || type == dropdown || type == popup);

        windows[win] = state;
        workspace_windows[active_workspace].push_back(win);
        updateWindowGeometry(win);
        createWindowPixmap(win);
        setWindowEventMask(win);
        focusWindow(win);
        dirty = true;
    }

    void unmanageWindow(xcb_window_t win) {
        auto it = windows.find(win);
        if (it == windows.end())
            return;

        destroyWindowPixmap(it->second);
        windows.erase(it);
        for (auto &ws : workspace_windows) {
            ws.erase(std::remove(ws.begin(), ws.end(), win), ws.end());
        }
        if (focusedWindow() == win)
            focusNextWindow();
        dirty = true;
    }

    void setWindowEventMask(xcb_window_t win) {
        uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_FOCUS_CHANGE;
        xcb_change_window_attributes(conn, win, XCB_CW_EVENT_MASK, &mask);
    }

    void createWindowPixmap(xcb_window_t win) {
        auto it = windows.find(win);
        if (it == windows.end())
            return;

        WindowState &state = it->second;
        destroyWindowPixmap(state);

        xcb_generic_error_t *error = nullptr;
        xcb_composite_name_window_pixmap_cookie_t cookie = xcb_composite_name_window_pixmap(conn, win);
        xcb_pixmap_t pixmap = xcb_composite_name_window_pixmap_reply(conn, cookie, &error);
        if (!pixmap || error) {
            if (error) free(error);
            return;
        }
        state.pixmap = pixmap;

        xcb_render_pictforminfo_t *format = xcb_render_find_visual_format(conn, root_visual);
        if (!format)
            return;

        state.picture = xcb_generate_id(conn);
        uint32_t values[] = { XCB_RENDER_REPEAT_NONE };
        xcb_render_create_picture(conn, state.picture, pixmap, format->id, XCB_RENDER_CP_REPEAT, values);
        xcb_flush(conn);
    }

    void destroyWindowPixmap(WindowState &state) {
        if (state.picture != XCB_NONE) {
            xcb_render_free_picture(conn, state.picture);
            state.picture = XCB_NONE;
        }
        if (state.pixmap != XCB_NONE) {
            xcb_free_pixmap(conn, state.pixmap);
            state.pixmap = XCB_NONE;
        }
    }

    void updateWindowGeometry(xcb_window_t win) {
        auto it = windows.find(win);
        if (it == windows.end())
            return;

        xcb_get_geometry_cookie_t cookie = xcb_get_geometry(conn, win);
        xcb_get_geometry_reply_t *geo = xcb_get_geometry_reply(conn, cookie, nullptr);
        if (!geo)
            return;

        it->second.x = geo->x;
        it->second.y = geo->y;
        it->second.width = geo->width;
        it->second.height = geo->height;
        free(geo);
    }

    void focusWindow(xcb_window_t win) {
        if (win == XCB_NONE)
            return;

        for (auto &entry : windows) {
            entry.second.focused = (entry.first == win);
        }
        xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, win, XCB_CURRENT_TIME);
        xcb_flush(conn);
        dirty = true;
    }

    xcb_window_t focusedWindow() const {
        for (auto const &entry : windows) {
            if (entry.second.focused)
                return entry.first;
        }
        return XCB_NONE;
    }

    void focusNextWindow() {
        auto &ws = workspace_windows[active_workspace];
        if (ws.empty())
            return;

        xcb_window_t current = focusedWindow();
        auto it = std::find(ws.begin(), ws.end(), current);
        if (it == ws.end() || ++it == ws.end())
            it = ws.begin();
        focusWindow(*it);
    }

    void focusPrevWindow() {
        auto &ws = workspace_windows[active_workspace];
        if (ws.empty())
            return;

        xcb_window_t current = focusedWindow();
        auto it = std::find(ws.begin(), ws.end(), current);
        if (it == ws.begin() || it == ws.end())
            it = ws.end();
        --it;
        focusWindow(*it);
    }

    void swapFocusedWindow(bool up) {
        auto &ws = workspace_windows[active_workspace];
        if (ws.size() < 2)
            return;

        xcb_window_t focused = focusedWindow();
        auto it = std::find(ws.begin(), ws.end(), focused);
        if (it == ws.end())
            return;

        int offset = up ? -1 : 1;
        int index = static_cast<int>(std::distance(ws.begin(), it));
        int target = (index + offset + static_cast<int>(ws.size())) % static_cast<int>(ws.size());
        std::swap(ws[index], ws[target]);
        dirty = true;
    }

    void toggleLayout() {
        layout_mode = 1 - layout_mode;
        dirty = true;
    }

    void gotoWorkspace(int idx) {
        if (idx < 0 || idx >= WORKSPACES || idx == active_workspace)
            return;

        for (auto win : workspace_windows[active_workspace])
            xcb_unmap_window(conn, win);

        active_workspace = idx;
        for (auto win : workspace_windows[active_workspace])
            xcb_map_window(conn, win);

        if (!workspace_windows[active_workspace].empty())
            focusWindow(workspace_windows[active_workspace].front());
        dirty = true;
    }

    void killFocusedWindow() {
        xcb_window_t win = focusedWindow();
        if (win == XCB_NONE)
            return;
        xcb_kill_client(conn, win);
    }

    void spawnTerminal() {
        if (fork() == 0) {
            execlp("xterm", "xterm", nullptr);
            _exit(1);
        }
    }

    void pollEvents(int timeout_ms) {
        xcb_generic_event_t *event;
        while ((event = xcb_poll_for_event(conn))) {
            handleEvent(event);
            free(event);
        }

        int fd = xcb_get_file_descriptor(conn);
        fd_set in_fds;
        FD_ZERO(&in_fds);
        FD_SET(fd, &in_fds);
        timeval tv { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        select(fd + 1, &in_fds, nullptr, nullptr, &tv);

        while ((event = xcb_poll_for_event(conn))) {
            handleEvent(event);
            free(event);
        }
    }

    void handleEvent(xcb_generic_event_t *event) {
        switch (event->response_type & ~0x80) {
            case XCB_MAP_REQUEST: {
                auto *ev = reinterpret_cast<xcb_map_request_event_t *>(event);
                if (shouldManage(ev->window)) {
                    manageWindow(ev->window);
                }
                xcb_map_window(conn, ev->window);
                xcb_flush(conn);
                break;
            }
            case XCB_CONFIGURE_REQUEST: {
                auto *ev = reinterpret_cast<xcb_configure_request_event_t *>(event);
                uint16_t value_mask = 0;
                std::array<uint32_t, 7> values;
                int idx = 0;
                if (ev->value_mask & XCB_CONFIG_WINDOW_X) values[idx++] = ev->x, value_mask |= XCB_CONFIG_WINDOW_X;
                if (ev->value_mask & XCB_CONFIG_WINDOW_Y) values[idx++] = ev->y, value_mask |= XCB_CONFIG_WINDOW_Y;
                if (ev->value_mask & XCB_CONFIG_WINDOW_WIDTH) values[idx++] = ev->width, value_mask |= XCB_CONFIG_WINDOW_WIDTH;
                if (ev->value_mask & XCB_CONFIG_WINDOW_HEIGHT) values[idx++] = ev->height, value_mask |= XCB_CONFIG_WINDOW_HEIGHT;
                if (ev->value_mask & XCB_CONFIG_WINDOW_BORDER_WIDTH) values[idx++] = ev->border_width, value_mask |= XCB_CONFIG_WINDOW_BORDER_WIDTH;
                if (ev->value_mask & XCB_CONFIG_WINDOW_SIBLING) values[idx++] = ev->sibling, value_mask |= XCB_CONFIG_WINDOW_SIBLING;
                if (ev->value_mask & XCB_CONFIG_WINDOW_STACK_MODE) values[idx++] = ev->stack_mode, value_mask |= XCB_CONFIG_WINDOW_STACK_MODE;

                if (windows.count(ev->window) && !windows[ev->window].floating) {
                    dirty = true;
                } else {
                    xcb_configure_window(conn, ev->window, value_mask, values.data());
                }
                break;
            }
            case XCB_DESTROY_NOTIFY: {
                auto *ev = reinterpret_cast<xcb_destroy_notify_event_t *>(event);
                unmanageWindow(ev->window);
                break;
            }
            case XCB_UNMAP_NOTIFY: {
                auto *ev = reinterpret_cast<xcb_unmap_notify_event_t *>(event);
                unmanageWindow(ev->window);
                break;
            }
            case XCB_CONFIGURE_NOTIFY: {
                auto *ev = reinterpret_cast<xcb_configure_notify_event_t *>(event);
                if (windows.count(ev->window)) {
                    windows[ev->window].x = ev->x;
                    windows[ev->window].y = ev->y;
                    windows[ev->window].width = ev->width;
                    windows[ev->window].height = ev->height;
                    dirty = true;
                }
                break;
            }
            case XCB_KEY_PRESS: {
                auto *ev = reinterpret_cast<xcb_key_press_event_t *>(event);
                handleKeyPress(ev);
                break;
            }
            default:
                break;
        }
    }

    void handleKeyPress(xcb_key_press_event_t *ev) {
        xcb_keysym_t sym = xcb_key_symbols_get_keysym(keysyms, ev->detail, ev->state & (XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_LOCK), 0);
        if (sym == XCB_KEY_SYM_Return && (ev->state & MOD)) {
            spawnTerminal();
        } else if (sym == XCB_KEY_SYM_q && (ev->state & MOD)) {
            killFocusedWindow();
        } else if (sym == XCB_KEY_SYM_space && (ev->state & MOD)) {
            toggleLayout();
        } else if (sym == XCB_KEY_SYM_h && (ev->state & MOD)) {
            focusPrevWindow();
        } else if (sym == XCB_KEY_SYM_l && (ev->state & MOD)) {
            focusNextWindow();
        } else if (sym == XCB_KEY_SYM_j && (ev->state & MOD)) {
            swapFocusedWindow(false);
        } else if (sym == XCB_KEY_SYM_k && (ev->state & MOD)) {
            swapFocusedWindow(true);
        } else if ((sym >= XCB_KEY_SYM_1 && sym <= XCB_KEY_SYM_4) && (ev->state & MOD)) {
            gotoWorkspace(static_cast<int>(sym - XCB_KEY_SYM_1));
        }
    }

    void redraw() {
        drawBackground();
        layoutWorkspace();
        compositeWindows();
        xcb_flush(conn);
    }

    void drawBackground() {
        xcb_rectangle_t rectangles[2];
        rectangles[0].x = 0;
        rectangles[0].y = 0;
        rectangles[0].width = screen->width_in_pixels;
        rectangles[0].height = screen->height_in_pixels / 2;
        rectangles[1].x = 0;
        rectangles[1].y = screen->height_in_pixels / 2;
        rectangles[1].width = screen->width_in_pixels;
        rectangles[1].height = screen->height_in_pixels - screen->height_in_pixels / 2;

        xcb_render_color_t top = { 0x2b2b, 0x33ff, 0x4d4d, 0xffff };
        xcb_render_color_t bottom = { 0x1b1b, 0x2244, 0x3333, 0xffff };
        xcb_render_fill_rectangles(conn, XCB_RENDER_PICT_OP_SRC, root_picture, top, 1, rectangles);
        rectangles[0].height = screen->height_in_pixels - screen->height_in_pixels / 2;
        rectangles[0].y = screen->height_in_pixels / 2;
        xcb_render_fill_rectangles(conn, XCB_RENDER_PICT_OP_SRC, root_picture, bottom, 1, rectangles);
    }

    void layoutWorkspace() {
        const auto &ws = workspace_windows[active_workspace];
        if (ws.empty())
            return;

        int screen_w = screen->width_in_pixels;
        int screen_h = screen->height_in_pixels;
        int master_width = (screen_w - 3 * GAP) / 2;
        int stack_width = screen_w - master_width - 3 * GAP;
        int master_height = screen_h - 2 * GAP;

        if (layout_mode == 1 || ws.size() == 1) {
            int x = GAP;
            int y = GAP;
            int w = screen_w - 2 * GAP;
            int h = screen_h - 2 * GAP;
            for (auto win : ws) {
                configureWindow(win, x, y, w, h);
            }
            return;
        }

        for (size_t i = 0; i < ws.size(); ++i) {
            xcb_window_t win = ws[i];
            if (i == 0) {
                configureWindow(win, GAP, GAP, master_width, master_height);
            } else {
                int height = (screen_h - (static_cast<int>(ws.size()) - 1) * GAP) / static_cast<int>(ws.size() - 1);
                int x = master_width + 2 * GAP;
                int y = GAP + (static_cast<int>(i - 1) * (height + GAP));
                configureWindow(win, x, y, stack_width, height);
            }
        }
    }

    void configureWindow(xcb_window_t win, int x, int y, int width, int height) {
        auto it = windows.find(win);
        if (it == windows.end())
            return;
        if (it->second.floating)
            return;

        it->second.x = x;
        it->second.y = y;
        it->second.width = width;
        it->second.height = height;

        uint32_t values[] = { static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(width), static_cast<uint32_t>(height) };
        uint16_t mask = XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT;
        xcb_configure_window(conn, win, mask, values);
    }

    void compositeWindows() {
        for (auto win : workspace_windows[active_workspace]) {
            auto it = windows.find(win);
            if (it == windows.end() || !it->second.picture)
                continue;

            int x = it->second.x;
            int y = it->second.y;
            int w = it->second.width;
            int h = it->second.height;
            if (w <= 0 || h <= 0)
                continue;

            xcb_render_composite(conn, XCB_RENDER_PICT_OP_OVER, it->second.picture, XCB_RENDER_PICTURE_NONE, root_picture, 0, 0, 0, 0, x, y, w, h);
            drawWindowBorder(x, y, w, h, it->second.focused);
        }
    }

    void drawWindowBorder(int x, int y, int width, int height, bool focused) {
        xcb_render_color_t color = focused ? xcb_render_color_t{0xffff, 0x99ff, 0x66ff, 0xffff} : xcb_render_color_t{0x8888, 0x8888, 0xaaaa, 0xffff};
        xcb_rectangle_t rects[4] = {
            { static_cast<int16_t>(x - BORDER), static_cast<int16_t>(y - BORDER), static_cast<uint16_t>(width + 2 * BORDER), static_cast<uint16_t>(BORDER) },
            { static_cast<int16_t>(x - BORDER), static_cast<int16_t>(y + height), static_cast<uint16_t>(width + 2 * BORDER), static_cast<uint16_t>(BORDER) },
            { static_cast<int16_t>(x - BORDER), static_cast<int16_t>(y), static_cast<uint16_t>(BORDER), static_cast<uint16_t>(height) },
            { static_cast<int16_t>(x + width), static_cast<int16_t>(y), static_cast<uint16_t>(BORDER), static_cast<uint16_t>(height) }
        };
        xcb_render_fill_rectangles(conn, XCB_RENDER_PICT_OP_OVER, root_picture, color, 4, rects);
    }

    void cleanup() {
        if (root_picture != XCB_NONE)
            xcb_render_free_picture(conn, root_picture);
        if (keysyms)
            xcb_key_symbols_free(keysyms);
        if (conn)
            xcb_disconnect(conn);
    }
#endif
};

int main() {
    Compositor compositor;
    if (!compositor.init())
        return 1;
    compositor.run();
    return 0;
}
