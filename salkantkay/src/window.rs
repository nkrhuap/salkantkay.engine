use sdl3_sys::error::SDL_GetError;
use sdl3_sys::events::{
    SDL_EVENT_QUIT, SDL_EVENT_WINDOW_CLOSE_REQUESTED, SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED,
    SDL_Event, SDL_EventType, SDL_PollEvent,
};
use sdl3_sys::init::{SDL_INIT_VIDEO, SDL_Init, SDL_Quit};
use sdl3_sys::properties::SDL_GetPointerProperty;
use sdl3_sys::video::{
    SDL_CreateWindow, SDL_DestroyWindow, SDL_GetWindowProperties, SDL_GetWindowSizeInPixels,
    SDL_PROP_WINDOW_WIN32_HWND_POINTER, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, SDL_WINDOW_RESIZABLE,
    SDL_WINDOW_VULKAN, SDL_Window,
};
use std::ffi::{CStr, c_int, c_void};
use std::mem::MaybeUninit;
use std::ptr;

pub struct WindowEvents {
    pub should_quit: bool,
    pub resized: Option<(u32, u32)>,
}

pub struct SdlWindow {
    handle: *mut SDL_Window,
}

impl SdlWindow {
    pub fn new(title: &CStr, width: u32, height: u32) -> Result<Self, String> {
        unsafe {
            if !SDL_Init(SDL_INIT_VIDEO) {
                return Err(format!("SDL_Init falhou: {}", last_sdl_error()));
            }

            let handle = SDL_CreateWindow(
                title.as_ptr(),
                width as c_int,
                height as c_int,
                SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE,
            );
            if handle.is_null() {
                let err = last_sdl_error();
                SDL_Quit();
                return Err(format!("SDL_CreateWindow falhou: {err}"));
            }

            Ok(Self { handle })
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

    pub fn poll_events(&self) -> WindowEvents {
        let mut out = WindowEvents {
            should_quit: false,
            resized: None,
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
                }
            }
        }

        out
    }
}

impl Drop for SdlWindow {
    fn drop(&mut self) {
        unsafe {
            if !self.handle.is_null() {
                SDL_DestroyWindow(self.handle);
                self.handle = ptr::null_mut();
            }
            SDL_Quit();
        }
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
