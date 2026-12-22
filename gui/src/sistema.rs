//! Estado do serviço e ações com pkexec.

use std::path::Path;
use std::process::Command;

pub struct MouseEstado {
    pub vidpid: String,
    pub anexado: bool,
    pub nome: String,
}

pub struct Estado {
    pub config: String,
    pub mouses: Vec<MouseEstado>,
}

pub fn ler_estado() -> Option<Estado> {
    let t = std::fs::read_to_string("/run/hidaccel/estado").ok()?;
    let mut e = Estado { config: String::new(), mouses: vec![] };
    for l in t.lines() {
        if let Some(r) = l.strip_prefix("config ") {
            e.config = r.to_string();
        } else if let Some(r) = l.strip_prefix("mouse ") {
            let mut it = r.splitn(4, ' ');
            let (_sysfs, vidpid, anex, nome) = (it.next(), it.next(), it.next(), it.next());
            if let (Some(v), Some(a)) = (vidpid, anex) {
                e.mouses.push(MouseEstado { vidpid: v.to_lowercase(), anexado: a == "1", nome: nome.unwrap_or("?").to_string() });
            }
        }
    }
    Some(e)
}

#[derive(PartialEq, Clone, Copy)]
pub enum Servico {
    NaoInstalado,
    Parado,
    Ativo,
}

const UNIDADES: [&str; 3] = [
    "/usr/lib/systemd/system/hidaccel.service",
    "/etc/systemd/system/hidaccel.service",
    "/lib/systemd/system/hidaccel.service",
];

pub fn servico() -> Servico {
    if !UNIDADES.iter().any(|u| Path::new(u).exists()) {
        return Servico::NaoInstalado;
    }
    let ativo = Command::new("systemctl")
        .args(["is-active", "--quiet", "hidaccel.service"])
        .status()
        .map(|s| s.success())
        .unwrap_or(false);
    if ativo { Servico::Ativo } else { Servico::Parado }
}

pub fn conf_ligada(conf: &Path) -> bool {
    match (std::fs::canonicalize("/etc/hidaccel.conf"), std::fs::canonicalize(conf)) {
        (Ok(a), Ok(b)) => a == b,
        _ => false,
    }
}

pub fn em_appimage() -> Option<String> {
    std::env::var("APPDIR").ok().filter(|d| Path::new(d).join("usr/bin/hidaccel").exists())
}

fn aspas(s: &str) -> String {
    format!("'{}'", s.replace('\'', "'\\''"))
}

/// Liga a config da interface ao serviço e inicia o serviço
/// (instalando a partir do AppImage, se preciso). Pede senha uma vez.
pub fn ativar(conf: &Path) -> Result<(), String> {
    let mut script = String::from("set -e\n");
    if servico() == Servico::NaoInstalado {
        let Some(appdir) = em_appimage() else {
            return Err("o serviço não está instalado: instale o pacote hidaccel da sua distribuição".into());
        };
        // root não enxerga a montagem FUSE do AppImage: copia antes para /tmp
        let tmp = std::env::temp_dir().join(format!("hidaccel-instalar-{}", std::process::id()));
        std::fs::create_dir_all(&tmp).map_err(|e| e.to_string())?;
        for (de, para) in [("usr/bin/hidaccel", "hidaccel"), ("usr/lib/hidaccel/hidaccel.bpf.o", "hidaccel.bpf.o")] {
            std::fs::copy(Path::new(&appdir).join(de), tmp.join(para)).map_err(|e| format!("copiar {de}: {e}"))?;
        }
        let t = tmp.to_string_lossy().to_string();
        script += &format!(
            "install -Dm755 {b} /usr/local/bin/hidaccel\n\
             install -Dm644 {o} /usr/local/lib/hidaccel/hidaccel.bpf.o\n\
             cat > /etc/systemd/system/hidaccel.service <<'FIM'\n\
             [Unit]\nDescription=hidaccel - aceleração de mouse estilo RawAccel (HID-BPF)\nAfter=systemd-udevd.service\n\n\
             [Service]\nExecStart=/usr/local/bin/hidaccel daemon --bpf /usr/local/lib/hidaccel/hidaccel.bpf.o\nRestart=on-failure\nRestartSec=2\n\n\
             [Install]\nWantedBy=multi-user.target\nFIM\n\
             rm -rf {d}\n",
            b = aspas(&format!("{t}/hidaccel")),
            o = aspas(&format!("{t}/hidaccel.bpf.o")),
            d = aspas(&t)
        );
    }
    if !conf.exists() {
        return Err("a config ainda não foi salva".into());
    }
    script += &format!(
        "ln -sfn {} /etc/hidaccel.conf\nsystemctl daemon-reload\nsystemctl enable hidaccel.service\nsystemctl restart hidaccel.service\n",
        aspas(&conf.to_string_lossy())
    );
    rodar_pkexec(&script)
}

pub fn parar() -> Result<(), String> {
    rodar_pkexec("systemctl disable --now hidaccel.service")
}

fn rodar_pkexec(script: &str) -> Result<(), String> {
    let saida = Command::new("pkexec")
        .args(["/bin/sh", "-c", script])
        .output()
        .map_err(|e| format!("pkexec: {e}"))?;
    if saida.status.success() {
        Ok(())
    } else if saida.status.code() == Some(126) || saida.status.code() == Some(127) {
        Err("autorização cancelada".into())
    } else {
        Err(String::from_utf8_lossy(&saida.stderr).trim().to_string())
    }
}
