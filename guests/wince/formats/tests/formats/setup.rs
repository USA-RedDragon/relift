use crate::common::*;
use relift_wince_formats::setup::{
    CpuFamily, Error, FileSource, Hive, Kind, Platform, RegValue, cpu_family, expand, parse_binary,
    parse_xml, standard_dir,
};

#[test]
fn binary_setup_round_trips_every_section() {
    let s = parse_binary(&build_setup(&bin_setup())).unwrap();
    assert_eq!(s.kind, Kind::Binary);
    assert_eq!(s.app_name, "Sample App");
    assert_eq!(s.provider, "Relift");
    assert_eq!(s.unsupported, ["HPC", "PALM PC2"]);
    assert_eq!(s.cpu_type, 2577);
    assert_eq!(s.os_min, (3, 0));
    assert_eq!(
        s.dirs,
        ["Program Files\\Sample", "Program Files\\Sample\\Software"]
    );
    assert_eq!(s.files.len(), 2);
    assert_eq!(s.files[0].path, "Program Files\\Sample\\sample.exe");
    assert_eq!(s.files[0].source, FileSource::Number(1));
    assert_eq!(s.files[0].flags, 2);
    assert_eq!(s.files[1].flags, 0x8000_0000);
    assert_eq!(s.registry.len(), 4);
    assert_eq!(s.registry[0].hive, Hive::LocalMachine);
    assert_eq!(s.registry[0].key, "Software\\Relift\\Sample");
    assert_eq!(s.registry[0].name, "Count");
    assert_eq!(s.registry[0].value, RegValue::Dword(7));
    assert!(s.registry[1].substitute);
    assert_eq!(
        s.registry[1].value,
        RegValue::Sz("%InstallDir%\\sample.exe".into())
    );
    assert_eq!(
        s.registry[2].value,
        RegValue::MultiSz(vec!["one".into(), "two".into()])
    );
    assert_eq!(s.registry[3].value, RegValue::Binary(vec![1, 2, 3]));
    assert_eq!(s.links.len(), 1);
    assert_eq!(s.links[0].path, "%CE11%\\Sample App.lnk");
    assert_eq!(s.links[0].target, "Program Files\\Sample\\sample.exe");
    assert!(!s.links[0].target_is_dir);
}

#[test]
fn dir_zero_is_the_install_dir_and_no_clobber_is_read() {
    let mut b = bin_setup();
    b.files = vec![(1, 0, 0, "root.dat")];
    b.keys = vec![(1, 1, 0, 0x0000_0002, b"X\0v\0".to_vec())];
    b.links = vec![];
    let s = parse_binary(&build_setup(&b)).unwrap();
    assert_eq!(s.files[0].path, "%InstallDir%\\root.dat");
    assert!(s.registry[0].no_clobber);
}

#[test]
fn bad_signature_and_short_files_are_named() {
    assert_eq!(parse_binary(b"").unwrap_err(), Error::BadSignature);
    assert_eq!(parse_binary(b"MSCX....").unwrap_err(), Error::BadSignature);
    assert_eq!(
        parse_binary(b"MSCE\0\0").unwrap_err(),
        Error::Truncated { what: "the header" }
    );
}

#[test]
fn dangling_ids_are_named_errors() {
    let mut b = bin_setup();
    b.dirs = vec![(1, vec![1, 99])];
    assert_eq!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::UnknownString { id: 99 }
    );
    let mut b = bin_setup();
    b.files = vec![(1, 7, 0, "x")];
    assert_eq!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::UnknownDir { id: 7 }
    );
    let mut b = bin_setup();
    b.keys = vec![(1, 5, 0, 0, b"a\0b\0".to_vec())];
    assert_eq!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::UnknownHive { id: 5 }
    );
    let mut b = bin_setup();
    b.hives = vec![(1, 9, vec![1])];
    assert_eq!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::UnknownHive { id: 1 }
    );
    let mut b = bin_setup();
    b.links = vec![(1, 11, 9, 1, vec![5])];
    assert_eq!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::UnknownFile { id: 9 }
    );
    let mut b = bin_setup();
    b.links = vec![(1, 40, 1, 1, vec![5])];
    assert_eq!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::UnknownBaseDir { id: 40 }
    );
}

#[test]
fn bad_offsets_counts_and_registry_data_are_named_errors() {
    let good = build_setup(&bin_setup());
    let mut bad = good.clone();
    put32(&mut bad, 68, 0x00FF_0000);
    assert!(matches!(
        parse_binary(&bad).unwrap_err(),
        Error::BadOffset { section: "FILES" }
    ));
    let mut bad = good.clone();
    bad[52..54].copy_from_slice(&60000u16.to_le_bytes());
    assert!(matches!(
        parse_binary(&bad).unwrap_err(),
        Error::BadCount { section: "FILES" }
    ));
    let mut bad = good.clone();
    put32(&mut bad, 60, 4);
    assert!(parse_binary(&bad).is_err());
    let mut b = bin_setup();
    b.keys = vec![(1, 1, 0, 0x0001_0001, b"Short\0\x01".to_vec())];
    assert!(matches!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::BadRegistryData { .. }
    ));
    let mut b = bin_setup();
    b.keys = vec![(1, 1, 0, 0, b"NoTerminator".to_vec())];
    assert!(matches!(
        parse_binary(&build_setup(&b)).unwrap_err(),
        Error::BadRegistryData { .. }
    ));
    let mut b = bin_setup();
    b.strings.truncate(2);
    b.dirs = vec![(1, vec![1])];
    let mut bytes = build_setup(&b);
    bytes.truncate(bytes.len() - 3);
    assert!(parse_binary(&bytes).is_err());
}

#[test]
fn cpu_types_map_to_families() {
    for (v, f) in [
        (0, CpuFamily::Any),
        (103, CpuFamily::Sh),
        (104, CpuFamily::Sh),
        (386, CpuFamily::X86),
        (486, CpuFamily::X86),
        (586, CpuFamily::X86),
        (601, CpuFamily::PowerPc),
        (603, CpuFamily::PowerPc),
        (604, CpuFamily::PowerPc),
        (620, CpuFamily::PowerPc),
        (821, CpuFamily::Motorola),
        (1824, CpuFamily::Arm),
        (2080, CpuFamily::Arm),
        (2336, CpuFamily::Arm),
        (2577, CpuFamily::Arm),
        (4000, CpuFamily::Mips),
        (10003, CpuFamily::Sh),
        (10004, CpuFamily::Sh),
        (10005, CpuFamily::Sh),
        (21064, CpuFamily::Alpha),
        (70001, CpuFamily::Arm),
        (1, CpuFamily::Unknown),
    ] {
        assert_eq!(cpu_family(v), f, "{v}");
    }
}

#[test]
fn path_macros_follow_the_platform_tables() {
    assert_eq!(
        standard_dir(1, Platform::HandheldPc),
        Some("\\Program Files")
    );
    assert_eq!(
        standard_dir(3, Platform::HandheldPc),
        Some("\\Windows\\Desktop")
    );
    assert_eq!(standard_dir(3, Platform::PocketPc2000), None);
    assert_eq!(
        standard_dir(11, Platform::PocketPc2000),
        Some("\\Windows\\Start Menu\\Programs")
    );
    assert_eq!(
        standard_dir(8, Platform::PocketPc2000),
        Some("\\Program Files\\Games")
    );
    assert_eq!(standard_dir(8, Platform::PocketPc2002AndLater), None);
    assert_eq!(
        standard_dir(17, Platform::PocketPc2002AndLater),
        Some("\\Windows\\Start Menu")
    );
    assert_eq!(
        standard_dir(4, Platform::PocketPc2002AndLater),
        Some("\\Windows\\StartUp")
    );
    assert_eq!(
        standard_dir(5, Platform::PocketPc2002AndLater),
        Some("\\My Documents")
    );
    assert_eq!(
        standard_dir(15, Platform::PocketPc2002AndLater),
        Some("\\Windows\\Fonts")
    );
    assert_eq!(standard_dir(0, Platform::HandheldPc), None);
    assert_eq!(standard_dir(18, Platform::HandheldPc), None);
}

#[test]
fn expand_replaces_known_macros_only() {
    let p = Platform::PocketPc2002AndLater;
    assert_eq!(
        expand("%CE1%\\X\\%InstallDir%", "\\Program Files\\A", p).unwrap(),
        "\\Program Files\\X\\\\Program Files\\A"
    );
    assert_eq!(expand("100% sure", "\\d", p).unwrap(), "100% sure");
    assert_eq!(expand("%unknown%", "\\d", p).unwrap(), "%unknown%");
    assert_eq!(expand("%ce5%", "\\d", p).unwrap(), "\\My Documents");
    assert_eq!(
        expand("%CE3%", "\\d", p).unwrap_err(),
        Error::UndefinedMacro {
            name: "%CE3%".into()
        }
    );
}

const XML: &str = r#"<?xml version="1.0" encoding="utf-8"?>
<wap-provisioningdoc>
  <characteristic type="Install">
    <parm name="OSVersionMin" value="5.1"/>
    <parm name="BuildNumberMin" value="0x10"/>
    <parm name="AppName" value="Sample App"/>
  </characteristic>
  <characteristic type="FileOperation">
    <characteristic type="%CE1%\Sample">
      <characteristic type="MakeDir"/>
      <characteristic type="sample.exe">
        <characteristic type="Extract">
          <parm name="Source" value="sample.exe"/>
        </characteristic>
      </characteristic>
    </characteristic>
    <characteristic type="%CE11%">
      <characteristic type="Sample.lnk">
        <characteristic type="Shortcut">
          <parm name="Source" value="%CE1%\Sample\sample.exe"/>
        </characteristic>
      </characteristic>
    </characteristic>
  </characteristic>
  <characteristic type="Registry">
    <characteristic type="HKLM\Software\Relift\Sample">
      <parm name="Count" value="7" datatype="integer"/>
      <parm name="Home" value="%CE1%\Sample"/>
      <parm name="Raw" value="0a0B ff" datatype="binary"/>
      <parm name="On" value="true" datatype="boolean"/>
      <parm name="@" value="default"/>
    </characteristic>
  </characteristic>
  <characteristic type="BrowserFavorite"/>
</wap-provisioningdoc>"#;

#[test]
fn provisioning_xml_reads_files_dirs_registry_and_shortcuts() {
    let s = parse_xml(XML).unwrap();
    assert_eq!(s.kind, Kind::Xml);
    assert_eq!(s.app_name, "Sample App");
    assert_eq!(s.os_min, (5, 1));
    assert_eq!(s.build_min, 0x10);
    assert_eq!(s.dirs, ["%CE1%\\Sample"]);
    assert_eq!(s.files.len(), 1);
    assert_eq!(s.files[0].path, "%CE1%\\Sample\\sample.exe");
    assert_eq!(s.files[0].source, FileSource::Name("sample.exe".into()));
    assert_eq!(s.links.len(), 1);
    assert_eq!(s.links[0].path, "%CE11%\\Sample.lnk");
    assert_eq!(s.links[0].target, "%CE1%\\Sample\\sample.exe");
    assert_eq!(s.registry.len(), 5);
    assert_eq!(s.registry[0].value, RegValue::Dword(7));
    assert_eq!(s.registry[0].key, "Software\\Relift\\Sample");
    assert_eq!(
        s.registry[2].value,
        RegValue::Binary(vec![0x0A, 0x0B, 0xFF])
    );
    assert_eq!(s.registry[3].value, RegValue::Dword(1));
    assert_eq!(s.registry[4].name, "");
    assert_eq!(s.ignored_operations, ["BrowserFavorite"]);
}

#[test]
fn malformed_xml_gives_named_errors() {
    assert!(matches!(
        parse_xml("<a><b></a>").unwrap_err(),
        Error::Xml(_)
    ));
    assert!(matches!(parse_xml("").unwrap_err(), Error::Xml(_)));
    assert!(matches!(
        parse_xml("<!DOCTYPE x [<!ENTITY a \"b\">]><wap-provisioningdoc/>").unwrap_err(),
        Error::Xml(_)
    ));
    assert_eq!(
        parse_xml("<other/>").unwrap_err(),
        Error::BadXml {
            what: "the root element is not wap-provisioningdoc"
        }
    );
    let bad_int = r#"<wap-provisioningdoc><characteristic type="Registry"><characteristic type="HKLM\A"><parm name="N" value="zz" datatype="integer"/></characteristic></characteristic></wap-provisioningdoc>"#;
    assert_eq!(
        parse_xml(bad_int).unwrap_err(),
        Error::BadValue { name: "N".into() }
    );
    let bad_hive = r#"<wap-provisioningdoc><characteristic type="Registry"><characteristic type="HKXX\A"/></characteristic></wap-provisioningdoc>"#;
    assert!(matches!(
        parse_xml(bad_hive).unwrap_err(),
        Error::BadXml { .. }
    ));
    let no_src = r#"<wap-provisioningdoc><characteristic type="FileOperation"><characteristic type="\d"><characteristic type="f"><characteristic type="Extract"/></characteristic></characteristic></characteristic></wap-provisioningdoc>"#;
    assert!(matches!(
        parse_xml(no_src).unwrap_err(),
        Error::BadXml { .. }
    ));
}

#[test]
fn deeply_nested_xml_is_bounded() {
    let mut s = String::from("<wap-provisioningdoc>");
    for _ in 0..300_000 {
        s.push_str("<characteristic type=\"x\"/>");
    }
    s.push_str("</wap-provisioningdoc>");
    assert!(matches!(parse_xml(&s).unwrap_err(), Error::Xml(_)));
}
