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
    pub indep: bool,
    pub inv_x: bool,
    pub inv_y: bool,
    pub rotacao: f64,
    pub snap: f64,
}

impl Default for Conf {
    fn default() -> Self {
        Conf {
            ligado: false,
            todos: true,
            lista: vec![],
            p: Parametros::default(),
            suav: 2.0,
            dpi: 800,
            indep: false,
            inv_x: false,
            inv_y: false,
            rotacao: 0.0,
            snap: 0.0,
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

fn ler_pontos(v: &str) -> Vec<(f64, f64)> {
    let mut p: Vec<(f64, f64)> = v
        .split([' ', ',', ';'])
        .filter_map(|t| {
            let (a, b) = t.split_once(':')?;
            Some((a.trim().parse().ok()?, b.trim().parse().ok()?))
        })
        .filter(|&(x, y): &(f64, f64)| x >= 0.0 && y >= 0.0)
        .collect();
    p.sort_by(|a, b| a.0.total_cmp(&b.0));
    p.dedup_by(|a, b| (a.0 - b.0).abs() < 1e-6);
    p.truncate(64);
    p
}

fn fmt_pontos(p: &[(f64, f64)]) -> String {
    p.iter()
        .map(|(x, y)| {
            let x = format!("{x:.2}");
            let x = x.trim_end_matches('0').trim_end_matches('.');
            format!("{x}:{y:.3}")
        })
        .collect::<Vec<_>>()
        .join(" ")
}

fn sim(v: &str) -> bool {
    matches!(v.to_lowercase().as_str(), "sim" | "1" | "true")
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
            "ligado" => c.ligado = sim(v),
            "inverter_x" => c.inv_x = sim(v),
            "inverter_y" => c.inv_y = sim(v),
            "metrica" => c.indep = v.eq_ignore_ascii_case("independente"),
            "unidade" => c.p.pol_s = matches!(v.to_lowercase().as_str(), "pols" | "pol/s" | "in/s"),
            "cauda" => c.p.cauda_alinhar = v.eq_ignore_ascii_case("alinhar"),
            "pontos" => c.p.pontos = ler_pontos(v),
            "pontos_v" => c.p.pontos_v = if v.eq_ignore_ascii_case("igual") { vec![] } else { ler_pontos(v) },
            "sensibilidade_v" => c.p.razao_v = n.unwrap_or(c.p.razao_v),
            "rotacao" => c.rotacao = n.unwrap_or(c.rotacao),
            "snapping" => c.snap = n.unwrap_or(c.snap),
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
                "pontos" => c.p.modo = Modo::Pontos,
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
    c.p.dpi = c.dpi as f64;
    if c.p.modo == Modo::Pontos {
        c.p.ganho = false;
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
         # curva por pontos (modo pontos): velocidade:multiplicador\n\
         pontos = {}\n\
         pontos_v = {}\n\
         cauda = {}\n\
         # unidade da velocidade da curva: cms (contagens/ms) ou pols (polegadas/s, usa o dpi)\n\
         unidade = {}\n\
         dpi = {}\n\
         metrica = {}\n\
         sensibilidade_v = {:.3}\n\
         inverter_x = {}\n\
         inverter_y = {}\n\
         rotacao = {:.1}\n\
         snapping = {:.1}\n",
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
        if c.p.pontos.is_empty() { "0:1".to_string() } else { fmt_pontos(&c.p.pontos) },
        if c.p.pontos_v.is_empty() { "igual".to_string() } else { fmt_pontos(&c.p.pontos_v) },
        if c.p.cauda_alinhar { "alinhar" } else { "limite" },
        if c.p.pol_s { "pols" } else { "cms" },
        c.dpi,
        if c.indep { "independente" } else { "euclidiana" },
        c.p.razao_v,
        if c.inv_x { "sim" } else { "nao" },
        if c.inv_y { "sim" } else { "nao" },
        c.rotacao,
        c.snap,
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
