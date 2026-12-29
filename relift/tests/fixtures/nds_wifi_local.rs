use super::{WIFI_ARM9_C, dsi_project_sources, read_peeks, tiny, tools};
use std::net::{Ipv4Addr, SocketAddrV4, UdpSocket};
use std::path::Path;
use std::process::Output;
use std::time::Duration;

const PEEK: [u32; 3] = [0x0210_0090, 0x0210_0094, 0x0210_0098];
const PORTS: &str = "--wifi-local";
const GUEST: &str = r#"
#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))
#define SDIO 0x04004A00

__attribute__((noinline)) static unsigned cmd(unsigned c, unsigned a)
{
    R32(SDIO + 0x1C) = 0;
    R32(SDIO + 4) = a;
    R16(SDIO) = (unsigned short)c;
    return R32(SDIO + 12);
}

__attribute__((noinline)) static void send(const unsigned short *words, unsigned n)
{
    cmd(0x0C35, 0x94000000 | ((0x1000 - 2 * n) << 9) | (2 * n));
    for (unsigned i = 0; i < n; ++i)
        R16(SDIO + 0x30) = words[i];
}

__attribute__((noinline)) static int recv(unsigned short *words)
{
    if (!(cmd(0x0434, 0x10000000 | (0x405 << 9)) & 1))
        return 0;
    cmd(0x1C35, 0x14000080 | (0xF80 << 9));
    for (unsigned i = 0; i < 64; ++i)
        words[i] = R16(SDIO + 0x30);
    return 1;
}

__attribute__((noinline, noreturn)) static void stop(void)
{
    R16(0x040001C0) = 0x8800;
    R16(0x040001C2) = 0;
    while (R16(0x040001C0) & 0x80) ;
    R16(0x040001C0) = 0x8000;
    R16(0x040001C2) = 0x40;
    for (;;)
        R8(0x04000301) = 0x80;
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    unsigned short rx[64];
    static const unsigned short done[2] = {1};
    static const unsigned short control[7] = {0, 8, 0, 2, 0x0100, 0, 0};
    static const unsigned short data[7] = {0, 8, 0, 2, 0x0101, 0, 0};
    static const unsigned short complete[4] = {0, 2, 0, 4};
    unsigned short packet[14] = {2, 22, 0, 0, 0x0202, 0x0403, 0x0605,
                                 0xAA02, 0xCCBB, 0xEEDD, 0xB588, ROLE_SEQ, ROLE_PAYLOAD, 0x56A5};
    R16(0x04004500) = 0x824a;
    while (R8(0x04004501) & 0x80) ;
    R16(0x04004500) = 0x8030;
    while (R8(0x04004501) & 0x80) ;
    R16(0x04004500) = 0x8110;
    while (R8(0x04004501) & 0x80) ;
    R16(SDIO + 0x24) = 0x100;
    cmd(3, 0);
    cmd(7, 0x10000);
    cmd(0x0434, 0x88000402);
    R32(0x02100090) = 0x574C0010;
    send(done, 2);
    if (!recv(rx) || rx[3] != 1) stop();
    R32(0x02100090) = 0x574C0020;
    send(control, 7);
    if (!recv(rx) || rx[5] >> 8 != 1) stop();
    R32(0x02100090) = 0x574C0030;
    send(data, 7);
    if (!recv(rx) || rx[5] >> 8 != 2) stop();
    R32(0x02100090) = 0x574C0040;
    send(complete, 4);
    if (!recv(rx) || rx[3] != 0x1001) stop();
    R32(0x02100090) = 0x574C0001;
    for (unsigned i = 0; i < ROLE_LIMIT; ++i) {
        if (!ROLE_REPLIES && !(i & 255)) send(packet, 14);
        if (recv(rx) && (rx[0] & 255) == 2 && rx[1] == 22 && rx[13] == 0x56A5) {
            R32(0x02100094) = rx[11];
            R32(0x02100098) = rx[12];
            if (ROLE_REPLIES) send(packet, 14);
            stop();
        }
    }
    stop();
}
"#;

fn build(root: &Path, replies: bool, seq: u16, payload: u16) -> std::path::PathBuf {
    let export = std::env::var_os("RELIFT_TEST_NDS_WIFI_EXPORT").is_some();
    let split = export || std::env::var_os("RELIFT_TEST_NDS_WIFI_ROLE").is_some();
    let guest = GUEST
        .replace("ROLE_LIMIT", if split { "100000000u" } else { "500000u" })
        .replace("ROLE_REPLIES", if replies { "1" } else { "0" })
        .replace("ROLE_SEQ", &seq.to_string())
        .replace("ROLE_PAYLOAD", &payload.to_string());
    let (project, cache) = dsi_project_sources(root, 2, WIFI_ARM9_C, &guest, &PEEK, false);
    let mut args = vec!["--cache-dir", &cache, "-j", "4", "build"];
    if export {
        args.extend(["--cpu", "x86-64"]);
    }
    let out = tiny::relift(&project, &args);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    root.join("cache/projects/sample/build/host/sample")
}

fn play(bin: &Path, options: &[&str]) -> Output {
    let split = std::env::var_os("RELIFT_TEST_NDS_WIFI_ROLE").is_some();
    let trace = if std::env::var_os("RELIFT_TEST_NDS_WIFI_TRACE").is_some() {
        Some(
            bin.parent()
                .expect("fixture build path")
                .join("wifi-sockets.log"),
        )
    } else {
        None
    };
    let mut command = if let Some(path) = &trace {
        let _ = std::fs::remove_file(path);
        let mut tool = relift_proc::command("strace");
        tool.args(["-f", "-e", "trace=socket", "-o"])
            .arg(path)
            .arg(bin);
        tool
    } else {
        relift_proc::command(bin)
    };
    let output = tiny::deadline::child_output(
        command
            .args([
                "--headless",
                "--no-save",
                "--console",
                "dsi",
                "--max-ticks",
                if split { "54000000000" } else { "900000000" },
            ])
            .args(options),
        Duration::from_secs(if split { 420 } else { 45 }),
    )
    .expect("bounded lifted guest run");
    if let Some(path) = trace {
        let log = std::fs::read_to_string(path).expect("socket syscall trace");
        assert_eq!(log.contains("socket(AF_INET"), !options.is_empty(), "{log}");
    }
    output
}

fn port(socket: &UdpSocket) -> u16 {
    socket.local_addr().expect("bound loopback socket").port()
}

fn check(out: Output, expected: [u32; 3]) {
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}{stderr}");
    assert_eq!(read_peeks(&stdout, &PEEK), expected, "{stdout}{stderr}");
}

fn cross_machine(root: &Path, listen: bool, local: SocketAddrV4, peer: SocketAddrV4) {
    assert!(!local.ip().is_loopback() && !peer.ip().is_loopback() && local.ip() != peer.ip());
    let (seq, payload, expected) = if listen {
        (0x9876, 0xFAD2, [0x574C_0001, 0x3456, 0x129D])
    } else {
        (0x3456, 0x129D, [0x574C_0001, 0x9876, 0xFAD2])
    };
    let bin = build(root, listen, seq, payload);
    let endpoints = format!("{local},{peer}");
    check(play(&bin, &[PORTS, &endpoints]), expected);
    println!("WIFI NETPAIR EXACT FRAME RX=1 TX>=1 listen={listen}");
}

fn packet(seq: u16, payload: u16) -> Vec<u8> {
    let mut bytes = b"RLND\x01\x00\x00\x16".to_vec();
    for word in [
        0u16, 0x0202, 0x0403, 0x0605, 0xAA02, 0xCCBB, 0xEEDD, 0xB588, seq, payload, 0x56A5,
    ] {
        bytes.extend(word.to_le_bytes());
    }
    bytes
}

fn reject_ingress(a: &Path, b: &Path) {
    let bind = || UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).expect("local UDP reservation");
    let reserve = bind();
    let peer = bind();
    let foreign = bind();
    let (local_port, peer_port) = (port(&reserve), port(&peer));
    let local = (Ipv4Addr::LOCALHOST, local_port);
    let peer_addr = (Ipv4Addr::LOCALHOST, peer_port);
    let endpoints = format!("{local_port}:{peer_port}");
    drop(reserve);
    check(play(b, &[]), [0x574C_0001, 0, 0]);
    drop(peer);
    check(play(a, &[PORTS, &endpoints]), [0x574C_0001, 0, 0]);
    let peer = UdpSocket::bind(peer_addr).expect("restart the peer on its prior endpoint");
    peer.set_read_timeout(Some(Duration::from_secs(5)))
        .expect("bound the proof peer");
    let out = std::thread::scope(|scope| {
        let guest = scope.spawn(|| play(a, &[PORTS, &endpoints]));
        let mut rx = [0u8; 2048];
        let expected = packet(0x3456, 0x129D);
        let mut observe = || {
            let (n, from) = peer.recv_from(&mut rx).expect("lifted peer TX checkpoint");
            assert_eq!(from, std::net::SocketAddr::from(local));
            assert_eq!(&rx[..n], expected);
        };
        observe();
        let poison = packet(0xFACE, 0xC0DE);
        let send = |socket: &UdpSocket, bytes: &[u8]| {
            assert_eq!(
                socket
                    .send_to(bytes, local)
                    .expect("authored UDP test frame"),
                bytes.len()
            );
        };
        send(&foreign, &poison);
        let mut version = poison.clone();
        version[4] = 2;
        send(&peer, &version);
        send(&peer, &poison[..poison.len() - 1]);
        let mut huge = poison;
        huge.resize(4096, 0xA5);
        send(&peer, &huge);
        observe();
        send(&peer, &packet(0x9876, 0xFAD2));
        guest.join().expect("bounded lifted run")
    });
    check(out, [0x574C_0001, 0x9876, 0xFAD2]);
    println!(
        "WIFI OFFLINE, ABSENT/RESTARTED PEER, MALFORMED, TRUNCATED, OVERSIZED AND FOREIGN CHECKS OK"
    );
}

#[test]
fn dsi_lifted_guests_exchange_loopback_frames() {
    if !tools() {
        relift_build::skip_test("clang, ld.lld or llvm-objcopy is not on PATH");
        return;
    }
    let root = tiny::scratch("e2e-nds-wifi-loopback");
    if let Some(path) = std::env::var_os("RELIFT_TEST_NDS_WIFI_EXPORT") {
        let path = Path::new(&path);
        std::fs::create_dir_all(path).expect("private netpair export directory");
        let a = build(&root.join("a"), false, 0x3456, 0x129D);
        let b = build(&root.join("b"), true, 0x9876, 0xFAD2);
        for (source, name) in [(a, "send"), (b, "listen")] {
            let target = path.join(name);
            let bytes = std::fs::read(&source).expect("read authored Wi-Fi peer");
            let mode = std::fs::metadata(source)
                .expect("read authored Wi-Fi peer permissions")
                .permissions();
            relift_cache::write_if_changed(&target, &bytes).expect("export authored Wi-Fi peer");
            std::fs::set_permissions(&target, mode)
                .expect("preserve exported Wi-Fi peer permissions");
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                assert_ne!(
                    std::fs::metadata(target)
                        .expect("read exported Wi-Fi peer permissions")
                        .permissions()
                        .mode()
                        & 0o100,
                    0,
                    "exported Wi-Fi peer {name} is not executable by its owner"
                );
            }
        }
        return;
    }
    if let Some(role) = std::env::var_os("RELIFT_TEST_NDS_WIFI_ROLE") {
        let addr = |name| {
            std::env::var(name)
                .expect("explicit Wi-Fi proof endpoint")
                .parse()
                .expect("numeric IPv4 endpoint")
        };
        let listen = match role.to_str() {
            Some("listen") => true,
            Some("send") => false,
            _ => panic!("invalid netpair role"),
        };
        cross_machine(
            &root,
            listen,
            addr("RELIFT_TEST_NDS_WIFI_LOCAL"),
            addr("RELIFT_TEST_NDS_WIFI_REMOTE"),
        );
        return;
    }
    let a = build(&root.join("a"), false, 0x3456, 0x129D);
    let b = build(&root.join("b"), true, 0x9876, 0xFAD2);
    let bind = || UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).expect("local UDP reservation");
    let (res_a, res_b) = (bind(), bind());
    let (pa, pb) = (port(&res_a), port(&res_b));
    let ap = format!("{pa}:{pb}");
    let bp = format!("{pb}:{pa}");
    drop((res_a, res_b));
    let (ra, rb) = std::thread::scope(|scope| {
        let rb = scope.spawn(|| play(&b, &[PORTS, &bp]));
        let ra = play(&a, &[PORTS, &ap]);
        (ra, rb.join().expect("peer B output"))
    });
    check(ra, [0x574C_0001, 0x9876, 0xFAD2]);
    check(rb, [0x574C_0001, 0x3456, 0x129D]);
    reject_ingress(&a, &b);
}
