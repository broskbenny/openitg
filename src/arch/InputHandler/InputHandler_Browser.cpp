/* Browser input preserves native InputFilter, key mapping and player assignments.
 * Keyboard timestamps come from DOM events, not the frame polling midpoint.
 * Gamepads retain their browser index and report independent device IDs.
 */
#include "global.h"
#include "InputHandler.h"
#include "InputMapper.h"
#include "GameState.h"
#include "Game.h"
#include "PrefsManager.h"
#include "SDL_utils.h"
#include "RageLog.h"
#include <emscripten/emscripten.h>
#include <cstring>

EM_JS(void, BrowserInputOpen, (), {
    const state = {keys: [], held: new Set(), sources:new Map(), pads: [], scheduled:false,
        hasPads:false,pendingDebounce:false,padChanged:false,poll:null};
    const diagnostics=new URLSearchParams(location.search).has("diagnostics");
    const gameplay=()=>Module.gameScreen==="ScreenGameplay";
    const canPump=()=>globalThis.openitgInput===state&&!document.hidden&&
        !globalThis.openitgPageDismissing&&(gameplay()||
        (Module.gameScreen==="ScreenTitleMenu"&&globalThis.openitgMenuState?.ready));
    // Title-menu keys and touch edges use the same event microtask, but
    // don't start the high-frequency gameplay poll timer in an idle menu.
    const statsForGameplay=()=>{
        const metrics=diagnostics&&gameplay()?globalThis.openitgPerformance?.gameplay:null;
        return metrics&&(metrics.inputPump||(metrics.inputPump={events:0,polls:0,idlePolls:0,idleChecks:0,totalMs:0,maxMs:0}));
    };
    const needsPoll=()=>state.hasPads||state.pendingDebounce;
    const pump=(source)=>{
        if(!canPump()){state.syncPoll();return;}
        const stats=statsForGameplay();
        if(source==="poll"&&!needsPoll()&&!state.padChanged&&!state.keys.length){
            if(stats)stats.idlePolls++;
            state.syncPoll();
            return;
        }
        state.padChanged=false;
        const began=stats?performance.now():0;
        Module._OpenITGInputPump?.();
        if(stats){
            if(source==="poll")stats.polls++;else stats.events++;
            const ms=performance.now()-began;stats.totalMs+=ms;stats.maxMs=Math.max(stats.maxMs,ms);
        }
    };
    // Arm the fast timer only while a gamepad or a native debounce edge
    // needs it. Keyboard-only idle gameplay must not wake the Window at 250 Hz.
    // The native frame input scan also calls this after updating debounce state.
    state.syncPoll=()=>{
        const active=canPump()&&gameplay();
        if(active&&needsPoll()){
            if(state.poll===null)state.poll=setInterval(()=>pump("poll"),4);
        } else {
            if(state.poll!==null){clearInterval(state.poll);state.poll=null;}
            if(active){
                const stats=statsForGameplay();
                if(stats)stats.idleChecks++;
            }
        }
    };
    const schedule=()=>{
        if(state.scheduled)return;
        state.scheduled=true;
        queueMicrotask(()=>{state.scheduled=false;pump("event");});
    };
    const timestamp = e => {
        let t = e?.timeStamp;
        const now = performance.now();
        if (t > now + 1000) t -= performance.timeOrigin;
        return Number.isFinite(t) && t >= 0 ? Math.min(t, now) : now;
    };
    // Multiple fingers and hardware keys can hold the same native button.
    // Send only the first press and final release; never release another
    // input source's hold or turn a repeated down into a new judgment.
    const setKey=(code,source,down,time)=>{
        let sources=state.sources.get(code);
        if(down){
            if(!sources){sources=new Set();state.sources.set(code,sources);}
            if(sources.has(source))return;
            sources.add(source);
            if(sources.size!==1)return;
            state.held.add(code);
        }else{
            if(!sources||!sources.delete(source))return;
            if(sources.size)return;
            state.sources.delete(code);state.held.delete(code);
        }
        state.keys.push({code,down,time});
        schedule();
    };
    state.virtualKey=(code,id,down,event)=>setKey(code,"pointer:"+id,down,timestamp(event));
    state.key = e => {
        if (!e.code || e.code === "Unidentified") return;
        // Don't capture browser chrome shortcuts, but keep gameplay keys in the game.
        if (!e.metaKey && !e.altKey &&
            (/^(Arrow|Numpad|Key|Digit|F[0-9])/.test(e.code) ||
             ["Space","Tab","Enter","Escape","Backspace"].includes(e.code)))
            e.preventDefault();
        setKey(e.code,"keyboard",e.type==="keydown",timestamp(e));
    };
    state.blur = () => {
        const time = performance.now();
        for (const code of state.held) state.keys.push({code, down: false, time});
        state.held.clear();state.sources.clear();
        schedule();
    };
    document.addEventListener("keydown", state.key, true);
    document.addEventListener("keyup", state.key, true);
    window.addEventListener("blur", state.blur);
    state.padChange=()=>{state.padChanged=true;schedule();};
    window.addEventListener("gamepadconnected",state.padChange);
    window.addEventListener("gamepaddisconnected",state.padChange);
    globalThis.openitgInput = state;
    state.visibility=()=>{if(document.hidden)state.blur();state.syncPoll();};
    document.addEventListener("visibilitychange",state.visibility);
    // Initial/frame scans and hotplug microtasks discover pads. Keyboard
    // edges still dispatch through their immediate event microtask.
});

EM_JS(void, BrowserInputClose, (), {
    const state = globalThis.openitgInput;
    if (!state) return;
    if(state.poll!==null)clearInterval(state.poll);
    state.poll=null;
    document.removeEventListener("visibilitychange",state.visibility);
    document.removeEventListener("keydown", state.key, true);
    document.removeEventListener("keyup", state.key, true);
    window.removeEventListener("blur", state.blur);
    window.removeEventListener("gamepadconnected",state.padChange);
    window.removeEventListener("gamepaddisconnected",state.padChange);
    delete globalThis.openitgInput;
});

EM_JS(int, BrowserReadKey, (char *code, int capacity, int *down, double *stamp), {
    const state = globalThis.openitgInput;
    if (!state || !state.keys.length) return 0;
    const event = state.keys.shift();
    const length = Math.min(capacity - 1, event.code.length);
    for (let i = 0; i < length; ++i) HEAPU8[code + i] = event.code.charCodeAt(i);
    HEAPU8[code + length] = 0;
    HEAP32[down >> 2] = event.down ? 1 : 0;
    HEAPF64[stamp >> 3] = event.time;
    return 1;
});

EM_JS(void, BrowserScanPads, (), {
    const state = globalThis.openitgInput;
    if (!state) return;
    try {
        state.pads = navigator.getGamepads ? Array.from(navigator.getGamepads()) : [];
    } catch (e) { state.pads = []; }
    state.hasPads=state.pads.some(pad=>pad&&pad.connected);
});

EM_JS(int, BrowserReadPad, (int index, float *buttons, float *axes, double *stamp), {
    const state = globalThis.openitgInput;
    const pad = state && state.pads[index];
    if (!pad || !pad.connected) return 0;
    for (let i = 0; i < 32; ++i) {
        const b = pad.buttons[i];
        HEAPF32[(buttons >> 2) + i] = b ? (b.pressed ? 1 : b.value) : 0;
    }
    for (let i = 0; i < 8; ++i)
        HEAPF32[(axes >> 2) + i] = pad.axes[i] || 0;
    const now = performance.now();
    const t = pad.timestamp;
    HEAPF64[stamp >> 3] = t > 0 && t <= now ? t : now;
    return pad.mapping === "standard" ? 2 : 1;
});

EM_JS(int, BrowserPadName, (int index, char *name, int capacity), {
    const state = globalThis.openitgInput;
    const pad = state && state.pads[index];
    if (!pad || !pad.connected) return 0;
    const bytes = new TextEncoder().encode(pad.id || "Browser gamepad");
    const length = Math.min(capacity - 1, bytes.length);
    HEAPU8.set(bytes.subarray(0, length), name);
    HEAPU8[name + length] = 0;
    return 1;
});

static RageTimer BrowserInputTime(double ms)
{
    const int64_t us = static_cast<int64_t>(ms * 1000.0);
    return RageTimer(int(us / 1000000), int(us % 1000000));
}

static int BrowserKey(const char *code)
{
    const size_t n = strlen(code);
    if (n == 4 && !strncmp(code, "Key", 3) && code[3] >= 'A' && code[3] <= 'Z')
        return KEY_Ca + code[3] - 'A';
    if (n == 6 && !strncmp(code, "Digit", 5) && code[5] >= '0' && code[5] <= '9')
        return KEY_C0 + code[5] - '0';
    if (n == 7 && !strncmp(code, "Numpad", 6) && code[6] >= '0' && code[6] <= '9')
        return KEY_KP_C0 + code[6] - '0';
    if (code[0] == 'F' && n >= 2 && n <= 3 && code[1] >= '1' && code[1] <= '9') {
        int f = atoi(code + 1);
        if (f >= 1 && f <= 16) return KEY_F1 + f - 1;
    }
    const struct { const char *code; int key; } map[] = {
        {"Space", KEY_SPACE}, {"Backspace", KEY_BACK}, {"Tab", KEY_TAB},
        {"Enter", KEY_ENTER}, {"Escape", KEY_ESC}, {"Pause", KEY_PAUSE},
        {"ArrowUp", KEY_UP}, {"ArrowDown", KEY_DOWN}, {"ArrowLeft", KEY_LEFT}, {"ArrowRight", KEY_RIGHT},
        {"Insert", KEY_INSERT}, {"Delete", KEY_DEL}, {"Home", KEY_HOME}, {"End", KEY_END},
        {"PageUp", KEY_PGUP}, {"PageDown", KEY_PGDN},
        {"ControlLeft", KEY_LCTRL}, {"ControlRight", KEY_RCTRL},
        {"ShiftLeft", KEY_LSHIFT}, {"ShiftRight", KEY_RSHIFT},
        {"AltLeft", KEY_LALT}, {"AltRight", KEY_RALT},
        {"MetaLeft", KEY_LMETA}, {"MetaRight", KEY_RMETA}, {"ContextMenu", KEY_MENU},
        {"NumLock", KEY_NUMLOCK}, {"ScrollLock", KEY_SCRLLOCK},
        {"CapsLock", KEY_CAPSLOCK}, {"PrintScreen", KEY_PRTSC},
        {"Minus", KEY_HYPHEN}, {"Equal", KEY_EQUAL}, {"BracketLeft", KEY_LBRACKET},
        {"BracketRight", KEY_RBRACKET}, {"Backslash", KEY_BACKSLASH},
        {"Semicolon", KEY_SEMICOLON}, {"Quote", KEY_SQUOTE}, {"Backquote", KEY_ACCENT},
        {"Comma", KEY_COMMA}, {"Period", KEY_PERIOD}, {"Slash", KEY_SLASH},
        {"IntlBackslash", KEY_OTHER_0}, {"NumpadDivide", KEY_KP_SLASH},
        {"NumpadMultiply", KEY_KP_ASTERISK}, {"NumpadSubtract", KEY_KP_HYPHEN},
        {"NumpadAdd", KEY_KP_PLUS}, {"NumpadDecimal", KEY_KP_PERIOD},
        {"NumpadEqual", KEY_KP_EQUAL}, {"NumpadEnter", KEY_KP_ENTER}
    };
    for (unsigned i = 0; i < sizeof(map)/sizeof(map[0]); ++i)
        if (!strcmp(code, map[i].code)) return map[i].key;
    return KEY_INVALID;
}

class InputHandler_Browser : public InputHandler
{
public:
    InputHandler_Browser(): m_game(NULL)
    {
        memset(m_levels, 0, sizeof(m_levels));
        memset(m_seen, 0, sizeof(m_seen));
        BrowserInputOpen();
        BrowserScanPads();
    }
    ~InputHandler_Browser() { BrowserInputClose(); }

    void Update(float /* delta */)
    {
        // SDL still supplies the window driver. Discard its duplicate input events.
        SDL_Event event;
        while (SDL_GetEvent(event, BROWSER_SDL_INPUT)) {}
        char code[64];
        int down;
        double stamp;
        while (BrowserReadKey(code, sizeof(code), &down, &stamp)) {
            const int key = BrowserKey(code);
            if (key != KEY_INVALID)
                ButtonPressed(DeviceInput(DEVICE_KEYBOARD, key, down ? 1.0f : 0.0f,
                    BrowserInputTime(stamp)), down != 0);
        }

        BrowserScanPads();
        const Game *game = GAMESTATE ? GAMESTATE->GetCurrentGame() : NULL;
        if (game != m_game) {
            memset(m_seen, 0, sizeof(m_seen));
            m_game = game;
        }
        int standardIndex = 0;
        bool mappingsChanged = false;
        double mappingMs = 0;
        for (int i = 0; i < NUM_JOYSTICKS; ++i) {
            float buttons[32], axes[8];
            float levels[NUM_JOYSTICK_BUTTONS] = {};
            RageTimer ts;
            const int padType = BrowserReadPad(i, buttons, axes, &stamp);
            if (padType == 2) {
                if (!m_seen[i] && game && INPUTMAPPER && PREFSMAN) {
                    if (PREFSMAN->m_bAutoMapOnJoyChange && !strcmp(game->m_szName, "dance")) {
                        const double began=emscripten_get_now();
                        mappingsChanged = MapStandardPad(InputDevice(DEVICE_JOY1+i), standardIndex) || mappingsChanged;
                        mappingMs+=emscripten_get_now()-began;
                    }
                    m_seen[i] = true;
                }
                ++standardIndex;
            } else if (!padType) {
                m_seen[i] = false;
            }
            if (padType) {
                ts = BrowserInputTime(stamp);
                for (int b = 0; b < 32; ++b)
                    levels[JOY_1 + b] = buttons[b];
                for (int a = 0; a < 8; ++a) {
                    const float x = axes[a];
                    levels[JOY_LEFT + a*2] = x < -0.5f ? -x : 0;
                    levels[JOY_RIGHT + a*2] = x > 0.5f ? x : 0;
                }
            }
            // Disconnection synthesizes releases and prevents stuck directions.
            for (int b = 0; b < NUM_JOYSTICK_BUTTONS; ++b) {
                if (levels[b] == m_levels[i][b]) continue;
                m_levels[i][b] = levels[b];
                ButtonPressed(DeviceInput(InputDevice(DEVICE_JOY1+i), b, levels[b], ts),
                    levels[b] > 0.5f);
            }
        }
        // Persist both hot-plug mappings in one write, not at page dismissal.
        if (mappingsChanged) {
            const double began=emscripten_get_now();
            INPUTMAPPER->SaveMappingsToDisk();
            LOG->Trace("Browser pad hotplug costs: map=%.3f ms persist=%.3f ms",
                mappingMs,emscripten_get_now()-began);
        }
        UpdateTimer();
    }

    void GetDevicesAndDescriptions(vector<InputDevice>& devices, vector<CString>& descriptions)
    {
        devices.push_back(DEVICE_KEYBOARD);
        descriptions.push_back("Keyboard");
        BrowserScanPads();
        for (int i = 0; i < NUM_JOYSTICKS; ++i) {
            char name[256];
            if (BrowserPadName(i, name, sizeof(name))) {
                devices.push_back(InputDevice(DEVICE_JOY1+i));
                descriptions.push_back(name);
            }
        }
    }

private:
    // Preserve all existing manual bindings. Standard pads can be used
    // immediately, including when first exposed by Chrome after a button press.
    bool MapStandardPad(InputDevice device, int index)
    {
        if (index >= GAME_CONTROLLER_INVALID) return false;
        for (int b = 0; b < NUM_JOYSTICK_BUTTONS; ++b)
            if (INPUTMAPPER->IsMapped(DeviceInput(device, b))) return false;
        bool changed = false;
        const GameController controller = static_cast<GameController>(index);
        const struct { int source; GameButton target; } mappings[] = {
            {JOY_15, DANCE_BUTTON_LEFT}, {JOY_16, DANCE_BUTTON_RIGHT},
            {JOY_13, DANCE_BUTTON_UP}, {JOY_14, DANCE_BUTTON_DOWN},
            {JOY_LEFT, DANCE_BUTTON_LEFT}, {JOY_RIGHT, DANCE_BUTTON_RIGHT},
            {JOY_UP, DANCE_BUTTON_UP}, {JOY_DOWN, DANCE_BUTTON_DOWN},
            {JOY_10, GAME_BUTTON_START}, {JOY_9, GAME_BUTTON_SELECT},
            {JOY_2, GAME_BUTTON_BACK}
        };
        for (unsigned i = 0; i < sizeof(mappings)/sizeof(mappings[0]); ++i) {
            const GameInput target(controller, mappings[i].target);
            for (int slot = 0; slot < NUM_GAME_TO_DEVICE_SLOTS; ++slot) {
                if (slot == 2) continue; // Reserved native keyboard defaults.
                DeviceInput existing;
                if (!INPUTMAPPER->GameToDevice(target, slot, existing)) {
                    INPUTMAPPER->SetInputMap(DeviceInput(device, mappings[i].source), target, slot);
                    changed = true;
                    break;
                }
            }
        }
        if (changed)
            LOG->Info("Browser standard pad %d mapped to player %d", int(device - DEVICE_JOY1), index+1);
        return changed;
    }
    const Game *m_game;
    bool m_seen[NUM_JOYSTICKS];
    float m_levels[NUM_JOYSTICKS][NUM_JOYSTICK_BUTTONS];
};

REGISTER_INPUT_HANDLER(Browser);
