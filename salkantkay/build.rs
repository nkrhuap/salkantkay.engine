mod abi_codegen;

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

fn resolve_target_dir(out_dir: &Path) -> PathBuf {
    // OUT_DIR is <target>/<profile>/build/<crate>-<hash>/out
    out_dir
        .ancestors()
        .nth(3)
        .map(Path::to_path_buf)
        .unwrap_or_else(|| {
            let profile = env::var("PROFILE").unwrap();
            let manifest_dir = env::var("CARGO_MANIFEST_DIR").unwrap();
            Path::new(&manifest_dir).join("target").join(profile)
        })
}

fn copy_shaders(src_dir: &Path, dst_dir: &Path) {
    if !src_dir.exists() {
        return;
    }
    fs::create_dir_all(dst_dir).expect("Falha ao criar diretório de shaders no target");
    for entry in fs::read_dir(src_dir).expect("Falha ao listar diretório de shaders") {
        let entry = entry.expect("Falha ao ler entrada de shader");
        let path = entry.path();
        if path.extension().and_then(|e| e.to_str()) == Some("spv")
            && let Some(file_name) = path.file_name()
        {
            fs::copy(&path, dst_dir.join(file_name))
                .expect("Falha ao copiar shader .spv para target");
        }
    }
}

fn main() {
    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let root_dir = manifest_dir.parent().unwrap();

    // Generate single-source-of-truth ABI files for C++23, Rust, and HLSL.
    abi_codegen::generate_all(root_dir, &manifest_dir);

    let static_lto = env::var_os("CARGO_FEATURE_STATIC_LTO").is_some();
    let build_dir = if static_lto {
        root_dir.join("build-static-lto")
    } else {
        root_dir.join("build")
    };

    let vcpkg_root = env::var("VCPKG_ROOT").expect(
        "A variável de ambiente VCPKG_ROOT não foi definida. Defina-a antes de compilar.",
    );
    let vcpkg_toolchain = format!("{}/scripts/buildsystems/vcpkg.cmake", vcpkg_root);

    let static_lto_arg = if static_lto {
        "-DNKRHUAP_STATIC_LTO=ON"
    } else {
        "-DNKRHUAP_STATIC_LTO=OFF"
    };

    let configure_status = Command::new("cmake")
        .args([
            "-S",
            root_dir.to_str().unwrap(),
            "-B",
            build_dir.to_str().unwrap(),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=clang-cl",
            "-DCMAKE_CXX_COMPILER=clang-cl",
            static_lto_arg,
            &format!("-DCMAKE_TOOLCHAIN_FILE={}", vcpkg_toolchain),
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        ])
        .status()
        .expect("Falha ao rodar configuração do CMake");
    assert!(configure_status.success());

    let build_status = Command::new("cmake")
        .args(["--build", build_dir.to_str().unwrap()])
        .status()
        .expect("Falha ao compilar a engine");
    assert!(build_status.success());

    let target_dir = resolve_target_dir(&out_dir);
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap();
    let (prefix, extension) = if target_os == "windows" {
        ("", "dll")
    } else {
        ("lib", "so")
    };

    let nkrhuap_lib = format!("{}nkrhuap.{}", prefix, extension);
    let sdl_lib = format!("{}SDL3.{}", prefix, extension);

    if !static_lto {
        let nkrhuap_source = build_dir.join(&nkrhuap_lib);
        assert!(
            nkrhuap_source.exists(),
            "Biblioteca compilada não encontrada em {}",
            nkrhuap_source.display()
        );
        fs::copy(&nkrhuap_source, target_dir.join(&nkrhuap_lib))
            .expect("Falha ao copiar nkrhuap para target");
    }

    let sdl_candidates = [
        build_dir.join(&sdl_lib),
        build_dir
            .join("vcpkg_installed")
            .join("x64-windows")
            .join("bin")
            .join(&sdl_lib),
    ];
    if let Some(sdl_source) = sdl_candidates.iter().find(|p| p.exists()) {
        fs::copy(sdl_source, target_dir.join(&sdl_lib))
            .expect("Falha ao copiar SDL3 para target");
    }

    copy_shaders(
        &build_dir.join("src").join("shaders"),
        &target_dir.join("shaders"),
    );

    println!(
        "cargo:rustc-link-search=native={}",
        build_dir.to_str().unwrap()
    );

    if target_os == "windows" {
        let manifest_installed = build_dir.join("vcpkg_installed").join("x64-windows");

        let mut config = vcpkg::Config::new();
        if manifest_installed.exists() {
            let lib_dir = manifest_installed.join("lib");
            println!("cargo:rustc-link-search=native={}", lib_dir.display());
            println!("cargo:rustc-link-lib=dylib=SDL3");
        } else {
            config.emit_includes(true).find_package("sdl3").unwrap();
        }
    }

    if static_lto {
        println!("cargo:rustc-link-lib=static=nkrhuap");
    } else {
        println!("cargo:rustc-link-lib=dylib=nkrhuap");
    }

    if target_os == "linux" {
        println!("cargo:rustc-link-arg=-Wl,-rpath,$ORIGIN");
    }

    println!("cargo:rerun-if-changed=abi_codegen.rs");
    println!("cargo:rerun-if-changed=../src/");
    println!("cargo:rerun-if-changed=../include/");
    println!("cargo:rerun-if-changed=../CMakeLists.txt");
    println!("cargo:rerun-if-changed=../vcpkg.json");
}
