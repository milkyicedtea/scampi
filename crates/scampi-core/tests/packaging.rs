use std::path::{Path, PathBuf};

const PNG_SIGNATURE: &[u8] = b"\x89PNG\r\n\x1a\n";

fn repo_root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn read(relative: &str) -> Vec<u8> {
    std::fs::read(repo_root().join(relative))
        .unwrap_or_else(|error| panic!("reading {relative}: {error}"))
}

fn u16_at(data: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([data[offset], data[offset + 1]])
}

fn u32_at(data: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes([
        data[offset],
        data[offset + 1],
        data[offset + 2],
        data[offset + 3],
    ])
}

#[derive(Debug)]
struct IconEntry {
    width: usize,
    height: usize,
    bits_per_pixel: u16,
    size: usize,
    offset: usize,
}

fn icon_entries(data: &[u8]) -> Vec<IconEntry> {
    assert!(data.len() >= 6, "truncated ICO header");
    assert_eq!(u16_at(data, 0), 0, "reserved header field");
    assert_eq!(u16_at(data, 2), 1, "not an icon resource");
    let count = u16_at(data, 4) as usize;
    assert!(count > 0);
    (0..count)
        .map(|index| {
            let offset = 6 + 16 * index;
            let width = data[offset] as usize;
            let height = data[offset + 1] as usize;
            IconEntry {
                width: if width == 0 { 256 } else { width },
                height: if height == 0 { 256 } else { height },
                bits_per_pixel: u16_at(data, offset + 6),
                size: u32_at(data, offset + 8) as usize,
                offset: u32_at(data, offset + 12) as usize,
            }
        })
        .collect()
}

#[test]
fn icon_header_has_expected_sizes_and_depth() {
    let data = read("assets/scampi.ico");
    let entries = icon_entries(&data);
    let widths: Vec<_> = entries.iter().map(|entry| entry.width).collect();
    for expected in [16, 32, 48, 256] {
        assert!(widths.contains(&expected), "missing {expected}px icon");
    }
    for entry in &entries {
        assert_eq!(entry.width, entry.height, "{entry:?}");
        assert_eq!(entry.bits_per_pixel, 32, "{entry:?}");
    }
}

#[test]
fn icon_entries_are_contiguous_and_well_formed() {
    let data = read("assets/scampi.ico");
    let entries = icon_entries(&data);
    let mut expected_offset = 6 + 16 * entries.len();
    for entry in &entries {
        assert_eq!(entry.offset, expected_offset, "{entry:?}");
        let end = entry.offset + entry.size;
        assert!(end <= data.len(), "{entry:?}");
        let blob = &data[entry.offset..end];
        if blob.starts_with(PNG_SIGNATURE) {
            assert!(entry.width >= 256, "small PNG icon: {entry:?}");
        } else {
            assert!(blob.len() >= 40, "{entry:?}");
            assert_eq!(u32_at(blob, 0), 40, "{entry:?}");
            assert_eq!(u32_at(blob, 4) as usize, entry.width, "{entry:?}");
            assert_eq!(u32_at(blob, 8) as usize, entry.height * 2, "{entry:?}");
        }
        expected_offset = end;
    }
    assert_eq!(expected_offset, data.len(), "trailing icon bytes");
}

#[test]
fn windows_build_script_is_ascii_without_bom() {
    let data = read("packaging/windows/build.ps1");
    assert!(!data.starts_with(&[0xef, 0xbb, 0xbf]), "UTF-8 BOM");
    assert!(
        data.iter().all(|byte| byte.is_ascii()),
        "non-ASCII byte in PowerShell script"
    );
    let script = String::from_utf8(data).unwrap();
    for required in [
        "cmake --install",
        "windeployqt",
        "scampi.exe",
        "Compress-Archive",
    ] {
        assert!(script.contains(required), "missing {required}");
    }
}

#[test]
fn windows_resource_embeds_the_scampi_icon() {
    let resource = String::from_utf8(read("apps/desktop/resources/scampi.rc.in")).unwrap();
    assert!(resource.contains("IDI_ICON1 ICON"));
    assert!(resource.contains("assets/scampi.ico"));
}

#[test]
fn cmake_installs_the_gui_and_windows_cli() {
    let cmake = String::from_utf8(read("apps/desktop/CMakeLists.txt")).unwrap();
    assert!(cmake.contains("install(TARGETS scampi RUNTIME DESTINATION bin)"));
    assert!(cmake.contains("scampi-cli.exe"));
    assert!(cmake.contains("if(WIN32)"));
    assert!(
        cmake.contains("target_sources(scampi PRIVATE \"${CMAKE_CURRENT_BINARY_DIR}/scampi.rc\")")
    );
}
