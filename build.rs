use std::fs;
use std::path::PathBuf;

const PRIVATE_TABLES: [(&str, &str); 6] = [
    ("LEONIDA_TATTOOOVERLAP_INC", "tattoooverlap.inc"),
    ("LEONIDA_SALONSLOTS_INC", "salonslots.inc"),
    ("LEONIDA_WEARKINDS_INC", "wearkinds.inc"),
    ("LEONIDA_EYEROWS_INC", "eyerows.inc"),
    ("LEONIDA_SECTIONBYTES_INC", "sectionbytes.inc"),
    ("LEONIDA_SALONLOOKS_INC", "salonlooks.inc"),
];

fn emit_rerun_tree(dir: &std::path::Path) {
    println!("cargo::rerun-if-changed={}", dir.display());
    if let Ok(entries) = fs::read_dir(dir) {
        let mut paths: Vec<_> = entries.flatten().map(|e| e.path()).collect();
        paths.sort();
        for p in paths {
            if p.is_dir() {
                emit_rerun_tree(&p);
            } else {
                println!("cargo::rerun-if-changed={}", p.display());
            }
        }
    }
}

fn main() {
    let root = PathBuf::from(std::env::var_os("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    let out = PathBuf::from(std::env::var_os("OUT_DIR").expect("OUT_DIR"));
    let compat_dir = root.join("compat");
    let wo_src = root.join("worldoutfits/src");
    let plugin_src = root.join("plugin/src");

    for dir in [&compat_dir, &wo_src, &plugin_src] {
        emit_rerun_tree(dir);
    }
    for var in ["CXX", "CXXFLAGS"] {
        println!("cargo::rerun-if-env-changed={var}");
    }

    // Optional build-time injection of the author's private tables. The public repository keeps only
    // stubs in plugin/src; a variable that points to the real table outside the repo copies it into
    // OUT_DIR/private_inc/, which goes ahead of plugin/src on the include path.
    let private_inc_dir = out.join("private_inc");
    let _ = fs::remove_dir_all(&private_inc_dir);
    let mut use_private_inc = false;
    for (var, name) in PRIVATE_TABLES {
        println!("cargo::rerun-if-env-changed={var}");
        let Some(val) = std::env::var_os(var).filter(|v| !v.is_empty()) else {
            continue;
        };
        let src_path = PathBuf::from(&val);
        assert!(
            src_path.is_file(),
            "{var} does not point to an existing file: {}",
            src_path.display()
        );
        println!("cargo::rerun-if-changed={}", src_path.display());
        fs::create_dir_all(&private_inc_dir).expect("create OUT_DIR/private_inc");
        fs::copy(&src_path, private_inc_dir.join(name))
            .unwrap_or_else(|e| panic!("copy private {name} into OUT_DIR: {e}"));
        use_private_inc = true;
    }

    let sources = [
        compat_dir.join("lo_runtime.cpp"),
        compat_dir.join("lo_pause_row.cpp"),
        // WorldOutfits (immersive world lockers)
        wo_src.join("game.cpp"),
        wo_src.join("hash.cpp"),
        wo_src.join("jobs.cpp"),
        wo_src.join("locker_scene.cpp"),
        wo_src.join("native_popup.cpp"),
        wo_src.join("outfit_wear.cpp"),
        wo_src.join("probe.cpp"),
        wo_src.join("spawn.cpp"),
        wo_src.join("spots.cpp"),
        // Wardrobe Studio (pause-menu pages: Wardrobe, Hair & Salon, Tattoo Parlor)
        plugin_src.join("autoadd.cpp"),
        plugin_src.join("bodyhide.cpp"),
        plugin_src.join("boneguard.cpp"),
        plugin_src.join("choicebox.cpp"),
        plugin_src.join("clotheswheel.cpp"),
        plugin_src.join("config.cpp"),
        plugin_src.join("eyelooks.cpp"),
        plugin_src.join("feet.cpp"),
        plugin_src.join("handview.cpp"),
        plugin_src.join("holster.cpp"),
        plugin_src.join("homewardrobe.cpp"),
        plugin_src.join("lashsource.cpp"),
        plugin_src.join("main.cpp"),
        plugin_src.join("mousezoom.cpp"),
        plugin_src.join("nativeshop.cpp"),
        plugin_src.join("nofill.cpp"),
        plugin_src.join("ownedindex.cpp"),
        plugin_src.join("pagemarks.cpp"),
        plugin_src.join("pauseentry.cpp"),
        plugin_src.join("payoutfix.cpp"),
        plugin_src.join("phonehold.cpp"),
        plugin_src.join("realsalon.cpp"),
        plugin_src.join("ringview.cpp"),
        plugin_src.join("room.cpp"),
        plugin_src.join("salon.cpp"),
        plugin_src.join("salonpress.cpp"),
        plugin_src.join("salonwords.cpp"),
        plugin_src.join("savedoutfits.cpp"),
        plugin_src.join("scriptcode.cpp"),
        plugin_src.join("shotfix.cpp"),
        plugin_src.join("slotmove.cpp"),
        plugin_src.join("staffdress.cpp"),
        plugin_src.join("store.cpp"),
        plugin_src.join("storecars.cpp"),
        plugin_src.join("storestaff.cpp"),
        plugin_src.join("studio.cpp"),
        plugin_src.join("takeoff.cpp"),
        plugin_src.join("takeoffall.cpp"),
        plugin_src.join("tattooclear.cpp"),
        plugin_src.join("tattoofree.cpp"),
        plugin_src.join("tattoohide.cpp"),
        plugin_src.join("tattoopage.cpp"),
        plugin_src.join("tattooreplace.cpp"),
        plugin_src.join("tattoostudio.cpp"),
        plugin_src.join("ui.cpp"),
        plugin_src.join("unlockrepair.cpp"),
        plugin_src.join("updatecheck.cpp"),
        plugin_src.join("util.cpp"),
        plugin_src.join("vaultbuy.cpp"),
        plugin_src.join("vest.cpp"),
        plugin_src.join("viewfix.cpp"),
        plugin_src.join("wardrobeopen.cpp"),
        plugin_src.join("wearany.cpp"),
        plugin_src.join("wheelkeep.cpp"),
        plugin_src.join("wornkits.cpp"),
    ];

    let mut b = cc::Build::new();
    b.cpp(true)
        .std("c++20")
        .opt_level(2)
        .debug(false)
        .cargo_metadata(false)
        .include(compat_dir.join("include"));

    if use_private_inc {
        b.include(&private_inc_dir);
    }

    b.include(&wo_src)
        .include(&plugin_src)
        .define("PENGVIN_NATIVE", "1")
        .flag("-include")
        .flag(compat_dir.join("include/lo_glibc.h"))
        .flag("-fPIC")
        .flag("-fno-gnu-unique")
        .flag("-fvisibility=hidden")
        .flag("-fvisibility-inlines-hidden")
        .flag("-Wno-unused-parameter")
        .flag("-Wno-missing-field-initializers")
        .flag("-Wno-sign-compare")
        .flag("-Wno-attributes")
        .flag("-Wno-class-memaccess")
        .flag(format!("-ffile-prefix-map={}=.", root.display()));

    for src in &sources {
        b.file(src);
    }

    b.compile("leonida_native");

    println!("cargo::rustc-link-search=native={}", out.display());
    println!("cargo::rustc-link-lib=static=leonida_native");
    println!("cargo::rustc-link-lib=stdc++");
    println!("cargo::rustc-link-lib=dl");
    println!("cargo::rustc-link-lib=pthread");
    println!("cargo::rustc-cdylib-link-arg=-Wl,-z,defs");
}
