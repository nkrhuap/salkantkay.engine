use glam::Vec2;
use sdl3_sys::error::SDL_GetError;
use sdl3_sys::events::{
    SDL_EVENT_GAMEPAD_ADDED, SDL_EVENT_GAMEPAD_REMOVED, SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP,
    SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_WHEEL, SDL_EVENT_QUIT,
    SDL_EVENT_WINDOW_CLOSE_REQUESTED, SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED, SDL_Event,
    SDL_EventType, SDL_PollEvent,
};
use sdl3_sys::gamepad::{
    SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY,
    SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
    SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_WEST, SDL_Gamepad, SDL_CloseGamepad,
    SDL_GetGamepadAxis, SDL_GetGamepadButton, SDL_GetGamepadID, SDL_GetGamepads, SDL_OpenGamepad,
};
use sdl3_sys::init::{SDL_INIT_GAMEPAD, SDL_INIT_VIDEO, SDL_Init, SDL_Quit};
use sdl3_sys::joystick::SDL_JoystickID;
use sdl3_sys::mouse::SDL_SetWindowRelativeMouseMode;
use sdl3_sys::properties::SDL_GetPointerProperty;
use sdl3_sys::scancode::{
    SDL_SCANCODE_A, SDL_SCANCODE_D, SDL_SCANCODE_E, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_F,
    SDL_SCANCODE_I, SDL_SCANCODE_L, SDL_SCANCODE_LCTRL, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_Q,
    SDL_SCANCODE_S, SDL_SCANCODE_SPACE, SDL_SCANCODE_W,
};
use sdl3_sys::stdinc::SDL_free;
use sdl3_sys::video::{
    SDL_CreateWindow, SDL_DestroyWindow, SDL_GetWindowProperties, SDL_GetWindowSizeInPixels,
    SDL_PROP_WINDOW_WIN32_HWND_POINTER, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER,
    SDL_WINDOW_RESIZABLE, SDL_Window,
};
use std::ffi::{CStr, c_int, c_void};
use std::mem::MaybeUninit;
use std::ptr;

const GAMEPAD_STICK_DEADZONE: f32 = 0.15;
const GAMEPAD_STICK_RESPONSE_EXP: f32 = 2.0;
const GAMEPAD_TRIGGER_THRESHOLD: f32 = 0.5;
const MAX_FRAME_DT_SEC: f32 = 0.1;

/// Camera mode contract ready to be consumed by `camera.rs` in Phase 4A.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
#[allow(dead_code)]
pub enum CameraMode {
    #[default]
    ThirdPerson,
    LockOn,
    InteractFocus,
    FreeFly,
}

/// Per-frame normalized input snapshot owned by the Rust frontend.
/// Zero heap allocations; consumed directly by camera and simulation controllers.
#[derive(Clone, Copy, Debug, Default)]
#[allow(dead_code)]
pub struct InputState {
    /// Horizontal movement axis in [-1, 1] (x = strafe right, y = forward).
    pub move_axis: Vec2,
    /// Vertical axis for FreeFly (Q/E or Crouch/Jump).
    pub vertical_axis: f32,
    /// Look delta in pixels (mouse relative) + curved stick input.
    pub look_delta: Vec2,
    /// Mouse wheel vertical delta.
    pub scroll_delta: f32,
    /// Clamped frame delta time in seconds.
    pub dt: f32,
    pub sprint: bool,
    pub jump: bool,
    pub crouch: bool,
    /// Edge-triggered camera mode toggles.
    pub toggle_lockon: bool,
    pub toggle_interact_focus: bool,
    pub toggle_freefly: bool,
    pub mouse_captured: bool,
}

pub struct WindowEvents {
    pub should_quit: bool,
    pub resized: Option<(u32, u32)>,
    pub input: InputState,
}

#[derive(Default)]
struct KeyState {
    w: bool,
    a: bool,
    s: bool,
    d: bool,
    q: bool,
    e: bool,
    space: bool,
    lshift: bool,
    lctrl: bool,
}

pub struct SdlWindow {
    handle: *mut SDL_Window,
    gamepad: *mut SDL_Gamepad,
    gamepad_id: SDL_JoystickID,
    prev_gp_lockon: bool,
    keys: KeyState,
    mouse_captured: bool,
}

impl SdlWindow {
    pub fn new(title: &CStr, width: u32, height: u32) -> Result<Self, String> {
        unsafe {
            if !SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) {
                return Err(format!("SDL_Init falhou: {}", last_sdl_error()));
            }

            let handle = SDL_CreateWindow(
                title.as_ptr(),
                width as c_int,
                height as c_int,
                SDL_WINDOW_RESIZABLE,
            );
            if handle.is_null() {
                let err = last_sdl_error();
                SDL_Quit();
                return Err(format!("SDL_CreateWindow falhou: {err}"));
            }

            let mut win = Self {
                handle,
                gamepad: ptr::null_mut(),
                gamepad_id: SDL_JoystickID(0),
                prev_gp_lockon: false,
                keys: KeyState::default(),
                mouse_captured: false,
            };
            win.open_first_gamepad();
            Ok(win)
        }
    }

    fn open_first_gamepad(&mut self) {
        if !self.gamepad.is_null() {
            return;
        }
        unsafe {
            let mut count: c_int = 0;
            let ids = SDL_GetGamepads(&mut count);
            if !ids.is_null() {
                if count > 0 {
                    let id = *ids;
                    let gp = SDL_OpenGamepad(id);
                    if !gp.is_null() {
                        self.gamepad = gp;
                        self.gamepad_id = id;
                    }
                }
                SDL_free(ids.cast::<c_void>());
            }
        }
    }

    fn set_mouse_capture(&mut self, capture: bool) {
        if self.mouse_captured == capture {
            return;
        }
        unsafe {
            if SDL_SetWindowRelativeMouseMode(self.handle, capture) {
                self.mouse_captured = capture;
            }
        }
    }

    pub fn native_handles(&self) -> Result<(*mut c_void, *mut c_void), String> {
        unsafe {
            let props = SDL_GetWindowProperties(self.handle);
            if props == 0 {
                return Err(format!(
                    "SDL_GetWindowProperties falhou: {}",
                    last_sdl_error()
                ));
            }

            #[cfg(target_os = "windows")]
            {
                let hwnd = SDL_GetPointerProperty(
                    props,
                    SDL_PROP_WINDOW_WIN32_HWND_POINTER,
                    ptr::null_mut(),
                );
                if hwnd.is_null() {
                    return Err("HWND Win32 indisponível na janela SDL3.".to_string());
                }
                let hinstance = SDL_GetPointerProperty(
                    props,
                    SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER,
                    ptr::null_mut(),
                );
                Ok((hwnd, hinstance))
            }

            #[cfg(not(target_os = "windows"))]
            {
                Err("Extração de handle nativo implementada apenas para Windows no momento.".to_string())
            }
        }
    }

    pub fn pixel_size(&self) -> (u32, u32) {
        let mut w: c_int = 0;
        let mut h: c_int = 0;
        unsafe {
            SDL_GetWindowSizeInPixels(self.handle, &mut w, &mut h);
        }
        (w.max(0) as u32, h.max(0) as u32)
    }

    pub fn poll_events(&mut self, raw_dt: f32) -> WindowEvents {
        let dt = raw_dt.clamp(0.0, MAX_FRAME_DT_SEC);
        let mut out = WindowEvents {
            should_quit: false,
            resized: None,
            input: InputState {
                dt,
                mouse_captured: self.mouse_captured,
                ..InputState::default()
            },
        };
        let mut event = MaybeUninit::<SDL_Event>::zeroed();

        unsafe {
            while SDL_PollEvent(event.as_mut_ptr()) {
                let ev = event.assume_init();
                let ev_type = SDL_EventType(ev.r#type);
                if ev_type == SDL_EVENT_QUIT || ev_type == SDL_EVENT_WINDOW_CLOSE_REQUESTED {
                    out.should_quit = true;
                } else if ev_type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED {
                    let w = ev.window.data1.max(0) as u32;
                    let h = ev.window.data2.max(0) as u32;
                    out.resized = Some((w, h));
                } else if ev_type == SDL_EVENT_KEY_DOWN || ev_type == SDL_EVENT_KEY_UP {
                    let down = ev.key.down;
                    let repeat = ev.key.repeat;
                    let sc = ev.key.scancode;
                    if sc == SDL_SCANCODE_W {
                        self.keys.w = down;
                    } else if sc == SDL_SCANCODE_A {
                        self.keys.a = down;
                    } else if sc == SDL_SCANCODE_S {
                        self.keys.s = down;
                    } else if sc == SDL_SCANCODE_D {
                        self.keys.d = down;
                    } else if sc == SDL_SCANCODE_Q {
                        self.keys.q = down;
                    } else if sc == SDL_SCANCODE_E {
                        self.keys.e = down;
                    } else if sc == SDL_SCANCODE_SPACE {
                        self.keys.space = down;
                    } else if sc == SDL_SCANCODE_LSHIFT {
                        self.keys.lshift = down;
                    } else if sc == SDL_SCANCODE_LCTRL {
                        self.keys.lctrl = down;
                    } else if down && !repeat {
                        if sc == SDL_SCANCODE_L {
                            out.input.toggle_lockon = true;
                        } else if sc == SDL_SCANCODE_I {
                            out.input.toggle_interact_focus = true;
                        } else if sc == SDL_SCANCODE_F {
                            out.input.toggle_freefly = true;
                        } else if sc == SDL_SCANCODE_ESCAPE {
                            self.set_mouse_capture(false);
                        }
                    }
                } else if ev_type == SDL_EVENT_MOUSE_BUTTON_DOWN {
                    if !self.mouse_captured {
                        self.set_mouse_capture(true);
                    }
                } else if ev_type == SDL_EVENT_MOUSE_MOTION {
                    if self.mouse_captured {
                        out.input.look_delta.x += ev.motion.xrel;
                        out.input.look_delta.y += ev.motion.yrel;
                    }
                } else if ev_type == SDL_EVENT_MOUSE_WHEEL {
                    out.input.scroll_delta += ev.wheel.y;
                } else if ev_type == SDL_EVENT_GAMEPAD_ADDED {
                    if self.gamepad.is_null() {
                        let gp = SDL_OpenGamepad(ev.gdevice.which);
                        if !gp.is_null() {
                            self.gamepad = gp;
                            self.gamepad_id = SDL_GetGamepadID(gp);
                        }
                    }
                } else if ev_type == SDL_EVENT_GAMEPAD_REMOVED {
                    if !self.gamepad.is_null() && ev.gdevice.which == self.gamepad_id {
                        SDL_CloseGamepad(self.gamepad);
                        self.gamepad = ptr::null_mut();
                        self.gamepad_id = SDL_JoystickID(0);
                        self.prev_gp_lockon = false;
                        self.open_first_gamepad();
                    }
                }
            }
        }

        // Compose keyboard movement axes.
        let kb_x = (self.keys.d as i32 - self.keys.a as i32) as f32;
        let kb_y = (self.keys.w as i32 - self.keys.s as i32) as f32;
        let kb_v = (self.keys.e as i32 - self.keys.q as i32) as f32;
        let mut move_axis = Vec2::new(kb_x, kb_y);
        let mut jump = self.keys.space;
        let mut sprint = self.keys.lshift;
        let crouch = self.keys.lctrl;

        // Poll active gamepad axes/buttons with radial deadzone.
        if !self.gamepad.is_null() {
            unsafe {
                let lx = norm_axis(SDL_GetGamepadAxis(self.gamepad, SDL_GAMEPAD_AXIS_LEFTX));
                let ly = -norm_axis(SDL_GetGamepadAxis(self.gamepad, SDL_GAMEPAD_AXIS_LEFTY));
                let rx = norm_axis(SDL_GetGamepadAxis(self.gamepad, SDL_GAMEPAD_AXIS_RIGHTX));
                let ry = norm_axis(SDL_GetGamepadAxis(self.gamepad, SDL_GAMEPAD_AXIS_RIGHTY));

                let left = apply_radial_deadzone(Vec2::new(lx, ly), GAMEPAD_STICK_DEADZONE);
                let right = apply_radial_deadzone(Vec2::new(rx, ry), GAMEPAD_STICK_DEADZONE);

                if left.length_squared() > 0.0 {
                    move_axis += left;
                }
                if right.length_squared() > 0.0 {
                    // Scale stick velocity to roughly match relative mouse delta.
                    out.input.look_delta += right * (550.0 * dt);
                }

                jump |= SDL_GetGamepadButton(self.gamepad, SDL_GAMEPAD_BUTTON_SOUTH);
                sprint |= SDL_GetGamepadButton(self.gamepad, SDL_GAMEPAD_BUTTON_WEST);

                let lockon_trigger =
                    norm_axis(SDL_GetGamepadAxis(self.gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER))
                        > GAMEPAD_TRIGGER_THRESHOLD;
                let lockon_btn = SDL_GetGamepadButton(self.gamepad, SDL_GAMEPAD_BUTTON_RIGHT_STICK)
                    || lockon_trigger;
                if lockon_btn && !self.prev_gp_lockon {
                    out.input.toggle_lockon = true;
                }
                self.prev_gp_lockon = lockon_btn;
            }
        }

        if move_axis.length_squared() > 1.0 {
            move_axis = move_axis.normalize();
        }

        out.input.move_axis = move_axis;
        out.input.vertical_axis = kb_v;
        out.input.jump = jump;
        out.input.sprint = sprint;
        out.input.crouch = crouch;
        out.input.mouse_captured = self.mouse_captured;
        out
    }
}

impl Drop for SdlWindow {
    fn drop(&mut self) {
        unsafe {
            if !self.gamepad.is_null() {
                SDL_CloseGamepad(self.gamepad);
                self.gamepad = ptr::null_mut();
            }
            if !self.handle.is_null() {
                SDL_DestroyWindow(self.handle);
                self.handle = ptr::null_mut();
            }
            SDL_Quit();
        }
    }
}

#[inline]
fn norm_axis(raw: i16) -> f32 {
    if raw >= 0 {
        (raw as f32) / 32767.0
    } else {
        (raw as f32) / 32768.0
    }
}

#[inline]
fn apply_radial_deadzone(v: Vec2, deadzone: f32) -> Vec2 {
    let len = v.length();
    if len <= deadzone {
        Vec2::ZERO
    } else {
        let remapped = ((len - deadzone) / (1.0 - deadzone)).min(1.0);
        // Smooth quadratic response curve for fine camera control near center.
        let curved = remapped.powf(GAMEPAD_STICK_RESPONSE_EXP);
        v * (curved / len)
    }
}

fn last_sdl_error() -> String {
    unsafe {
        let ptr = SDL_GetError();
        if ptr.is_null() {
            return String::from("erro desconhecido");
        }
        CStr::from_ptr(ptr).to_string_lossy().into_owned()
    }
}
