mod app;
mod config;
mod input;
mod keys;
mod layout;
mod obs;
mod overlay;
mod scene;
mod state;

use std::{
    ffi::{CString, c_char, c_int},
    os::unix::ffi::OsStrExt,
};

unsafe extern "C" {
    fn inputetch_qt_run(argc: c_int, argv: *mut *mut c_char) -> c_int;
}

fn main() -> std::process::ExitCode {
    let Ok(args) = std::env::args_os()
        .map(|s| CString::new(s.as_bytes()))
        .collect::<Result<Vec<_>, _>>()
    else {
        return std::process::ExitCode::FAILURE;
    };
    let mut args: Vec<Vec<u8>> = args.into_iter().map(CString::into_bytes_with_nul).collect();
    let argc = args.len() as c_int;
    let mut pointers: Vec<_> = args
        .iter_mut()
        .map(|arg| arg.as_mut_ptr().cast::<c_char>())
        .collect();
    pointers.push(std::ptr::null_mut());
    // Qt may alter argc and the argv array. All mutable backing buffers outlive QApplication.
    let status = unsafe { inputetch_qt_run(argc, pointers.as_mut_ptr()) };
    std::process::ExitCode::from(status.clamp(0, 255) as u8)
}
