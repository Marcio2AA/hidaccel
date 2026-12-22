//! Leitura e gravação de ~/.config/hidaccel/hidaccel.conf

use crate::curva::{Modo, Parametros};
use std::path::{Path, PathBuf};

#[derive(Clone, PartialEq, Debug)]
pub struct Conf {
    pub ligado: bool,
    pub todos: bool,
    pub lista: Vec<String>,
    pub p: Parametros,
    pub suav: f64,
    pub dpi: i32,
}

impl Default for Conf {
    fn default() -> Self {
        Conf {
            ligado: false,
            todos: true,
            lista: vec![],
            p: Parametros { modo: Modo::Linear, ganho: true, sens: 1.0, acel: 0.02, expo: 2.0, offset: 3.0, cap: 1.5 },
            suav: 2.0,
            dpi: 800,
        }
    }
}

pub fn caminho() -> PathBuf {
    let base = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .unwrap_or_else(|| PathBuf::from(std::env::var_os("HOME").unwrap_or_default()).join(".config"));
    base.join("hidaccel").join("hidaccel.conf")
}

pub fn carregar(arq: &Path) -> Option<Conf> {
    let texto = std::fs::read_to_string(arq).ok()?;
    let mut c = Conf::default();
    c.ligado = true; // sem a chave "ligado", o daemon considera ligado
    for linha in texto.lines() {
        let linha = linha.split('#').next().unwrap_or("").trim();
        let Some((k, v)) = linha.split_once('=') else { continue };
        let (k, v) = (k.trim(), v.trim());
        let n = v.parse::<f64>().ok();
        match k {
            "ligado" => c.ligado = matches!(v.to_lowercase().as_str(), "sim" | "1" | "true"),
            "dispositivos" => {
                let itens: Vec<String> = v.split([' ', ',']).filter(|s| !s.is_empty()).map(|s| s.to_lowercase()).collect();
                c.todos = itens.iter().any(|s| s == "*");
                c.lista = itens.into_iter().filter(|s| s != "*").collect();
            }
            "modo" => match v.to_lowercase().as_str() {
                "desligado" => c.ligado = false,
                "classic" => c.p.modo = Modo::Classic,
                "natural" => c.p.modo = Modo::Natural,
                "power" => c.p.modo = Modo::Power,
                _ => c.p.modo = Modo::Linear,
            },
            "estilo" => c.p.ganho = !v.eq_ignore_ascii_case("legado"),
            "sensibilidade" => c.p.sens = n.unwrap_or(c.p.sens),
            "aceleracao" => c.p.acel = n.unwrap_or(c.p.acel),
            "expoente" => c.p.expo = n.unwrap_or(c.p.expo),
            "offset" => c.p.offset = n.unwrap_or(c.p.offset),
            "cap" | "limite" => c.p.cap = n.unwrap_or(c.p.cap),
            "suavizacao_ms" => c.suav = n.unwrap_or(c.suav),
            "dpi" => c.dpi = n.map(|d| d as i32).unwrap_or(c.dpi),
            _ => {}
        }
    }
    Some(c)
}

pub fn texto(c: &Conf) -> String {
    let disp = if c.todos { "*".to_string() } else { c.lista.join(" ") };
    format!(
        "# hidaccel — gerado pela interface gráfica (pode editar à mão)\n\
         # O serviço aplica as mudanças assim que o arquivo é salvo.\n\
         ligado = {}\n\
         dispositivos = {}\n\
         modo = {}\n\
         estilo = {}\n\
         sensibilidade = {:.3}\n\
         aceleracao = {:.4}\n\
         expoente = {:.2}\n\
         offset = {:.2}\n\
         cap = {:.2}\n\
         suavizacao_ms = {:.1}\n\
         # só usado pela interface (escala do gráfico)\n\
         dpi = {}\n",
        if c.ligado { "sim" } else { "nao" },
        disp,
        c.p.modo.nome(),
        if c.p.ganho { "ganho" } else { "legado" },
        c.p.sens,
        c.p.acel,
        c.p.expo,
        c.p.offset,
        c.p.cap,
        c.suav,
        c.dpi
    )
}

pub fn salvar(arq: &Path, c: &Conf) -> std::io::Result<()> {
    if let Some(d) = arq.parent() {
        std::fs::create_dir_all(d)?;
    }
    let tmp = arq.with_extension("conf.tmp");
    std::fs::write(&tmp, texto(c))?;
    std::fs::rename(&tmp, arq)
}
