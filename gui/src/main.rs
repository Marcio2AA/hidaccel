// hidaccel-gui — interface gráfica do hidaccel

mod conf;
mod curva;
mod sistema;

use conf::Conf;
use curva::{Modo, Parametros};
use sistema::Servico;
use slint::{Model, ModelRc, SharedString, VecModel};
use std::cell::RefCell;
use std::path::PathBuf;
use std::rc::Rc;
use std::time::Duration;

slint::include_modules!();

const N_PONTOS: usize = 220;

struct App {
    conf: Conf,
    caminho: PathBuf,
    ids_mouses: Vec<String>,
    xmax: f64,
    ymax: f64,
    amostras: Vec<f64>,
    tam: (f64, f64),
    erro_salvar: Option<String>,
    msg_acao: Option<String>,
    /// arrastando um ponto: a escala do gráfico fica parada
    arrastando: bool,
    /// editando a curva vertical (modo pontos com curva vertical separada)
    editando_v: bool,
    /// modelo fixo dos pontos: recriá-lo destruiria o ponto que está sendo arrastado
    modelo_pontos: Rc<VecModel<PontoUi>>,
    /// histórico: "total" no momento do último "Limpar"
    hist_limpo: u64,
}

/// /run/hidaccel/historico, gravado pelo serviço
#[derive(Default)]
struct Hist {
    total: u64,
    taxa: f64,
    taxa_min: f64,
    taxa_max: f64,
    jitter_us: f64,
    media_us: f64,
    v: Vec<f64>,
}

fn ler_hist() -> Option<Hist> {
    // HIDACCEL_HISTORICO: outro arquivo (testes)
    let arq = std::env::var("HIDACCEL_HISTORICO").unwrap_or_else(|_| "/run/hidaccel/historico".into());
    let t = std::fs::read_to_string(arq).ok()?;
    let mut h = Hist::default();
    for l in t.lines() {
        let Some((k, v)) = l.split_once(' ') else { continue };
        let n = v.trim().parse::<f64>().unwrap_or(0.0);
        match k {
            "total" => h.total = n as u64,
            "taxa" => h.taxa = n,
            "taxa_min" => h.taxa_min = n,
            "taxa_max" => h.taxa_max = n,
            "jitter_us" => h.jitter_us = n,
            "media_us" => h.media_us = n,
            "v" => h.v = v.split_whitespace().filter_map(|x| x.parse().ok()).collect(),
            _ => {}
        }
    }
    Some(h)
}

/// barras do histórico no gráfico e o resumo em texto
fn atualizar_hist(ui: &JanelaPrincipal, app: &mut App) {
    let h = ler_hist().unwrap_or_default();
    if h.total < app.hist_limpo {
        app.hist_limpo = 0; // o serviço reiniciou
    }
    let novos = (h.total - app.hist_limpo).min(h.v.len() as u64) as usize;
    let v = &h.v[h.v.len() - novos..];
    if v.is_empty() || !ui.get_mostrar_hist() {
        ui.set_hist_caminho(SharedString::new());
        ui.set_hist_texto(
            if v.is_empty() && ui.get_mostrar_hist() { "Histórico: sem dados ainda, mexa o mouse" } else { "" }.into(),
        );
        return;
    }
    const NB: usize = 60;
    let mut b = [0usize; NB];
    for x in v {
        let i = ((x / app.xmax) * NB as f64) as usize;
        b[i.min(NB - 1)] += 1;
    }
    let maior = *b.iter().max().unwrap_or(&1) as f64;
    let (w, ht) = app.tam;
    let larg = w / NB as f64;
    let mut cam = String::new();
    for (i, c) in b.iter().enumerate() {
        if *c == 0 {
            continue;
        }
        let x0 = i as f64 * larg + 1.0;
        let x1 = (i + 1) as f64 * larg - 1.0;
        let y = ht - (*c as f64 / maior) * ht * 0.45;
        cam += &format!("M {x0:.1} {ht:.1} L {x0:.1} {y:.1} L {x1:.1} {y:.1} L {x1:.1} {ht:.1} Z ");
    }
    ui.set_hist_caminho(cam.into());
    let pico = v.iter().cloned().fold(0.0, f64::max);
    let rms = (v.iter().map(|x| x * x).sum::<f64>() / v.len() as f64).sqrt();
    let dpi = app.conf.dpi;
    let jit = if h.media_us > 0.0 { h.jitter_us / h.media_us * 100.0 } else { 0.0 };
    ui.set_hist_texto(
        format!(
            "Pico {} c/ms ({} m/s) · RMS {} c/ms · {} janelas · {} Hz ({}–{}) · jitter {} µs ({}%)",
            num(pico, 1),
            num(ms_de(pico, dpi), 2),
            num(rms, 1),
            v.len(),
            num(h.taxa, 0),
            num(h.taxa_min, 0),
            num(h.taxa_max, 0),
            num(h.jitter_us, 1),
            num(jit, 0)
        )
        .into(),
    );
    app.hist_limpo = app.hist_limpo.min(h.total);
}

/// número com vírgula decimal (pt-BR)
fn num(v: f64, casas: usize) -> String {
    format!("{:.*}", casas, v).replace('.', ",")
}

fn ms_de(cms: f64, dpi: i32) -> f64 {
    cms * 25.4 / dpi.max(1) as f64
}

fn para_ui(ui: &JanelaPrincipal, c: &Conf) {
    ui.set_ligado(c.ligado);
    ui.set_todos(c.todos);
    ui.set_modo(c.p.modo.indice());
    ui.set_estilo(if c.p.ganho { 0 } else { 1 });
    ui.set_sens(c.p.sens as f32);
    ui.set_acel(c.p.acel as f32);
    ui.set_expo(c.p.expo as f32);
    ui.set_offset(c.p.offset as f32);
    ui.set_cap(c.p.cap as f32);
    ui.set_suav(c.suav as f32);
    ui.set_dpi(c.dpi);
    ui.set_unidade(if c.p.pol_s { 1 } else { 0 });
    ui.set_metrica(if c.indep { 1 } else { 0 });
    ui.set_razao_v(c.p.razao_v as f32);
    ui.set_v_separada(!c.p.pontos_v.is_empty());
    ui.set_inv_x(c.inv_x);
    ui.set_inv_y(c.inv_y);
    ui.set_rotacao(c.rotacao as f32);
    ui.set_snap(c.snap as f32);
    ui.set_cauda(c.p.cauda as i32);
    ui.set_cauda_incl(c.p.cauda_incl as f32);
    ui.set_snap_suave(if c.snap_suave { 1 } else { 0 });
    ui.set_suav_saida(c.suav_saida as f32);
    ui.set_meia_vida(if c.meia_vida { 1 } else { 0 });
    ui.set_polling(c.polling_hz);
    ui.set_bias(c.bias as f32);
    ui.set_dim_dir(c.dim[0] as f32);
    ui.set_dim_cima(c.dim[1] as f32);
    ui.set_dim_esq(c.dim[2] as f32);
    ui.set_dim_baixo(c.dim[3] as f32);
    ui.set_dim_diag(c.dim_diag as f32);
    ui.set_dim_vel(if c.dim_vel { 1 } else { 0 });
    ui.set_mao_escala(c.mao_escala as f32);
    ui.set_mao_limite(c.mao_limite as f32);
    ui.set_mao_modo(c.mao_modo);
    ui.set_mao_vel(if c.mao_vel { 1 } else { 0 });
    ui.set_mao_suav(c.mao_suav);
}

fn de_ui(ui: &JanelaPrincipal, antes: &Conf) -> Conf {
    let r = |v: f32, casas: i32| {
        let k = 10f64.powi(casas);
        (v as f64 * k).round() / k
    };
    Conf {
        ligado: ui.get_ligado(),
        todos: ui.get_todos(),
        lista: antes.lista.clone(),
        p: Parametros {
            modo: Modo::de_indice(ui.get_modo()),
            // no modo pontos os pontos são o próprio multiplicador (como no Custom Curve)
            ganho: ui.get_estilo() == 0 && ui.get_modo() != Modo::Pontos.indice(),
            sens: r(ui.get_sens(), 3),
            acel: r(ui.get_acel(), 4),
            expo: r(ui.get_expo(), 2),
            offset: r(ui.get_offset(), 2),
            cap: r(ui.get_cap(), 2),
            pontos: antes.p.pontos.clone(),
            pontos_v: if ui.get_v_separada() { antes.p.pontos_v.clone() } else { vec![] },
            cauda: ui.get_cauda().clamp(0, 2) as u8,
            cauda_incl: r(ui.get_cauda_incl(), 4),
            pol_s: ui.get_unidade() == 1,
            dpi: ui.get_dpi() as f64,
            razao_v: r(ui.get_razao_v(), 2),
        },
        suav: r(ui.get_suav(), 1),
        dpi: ui.get_dpi(),
        indep: ui.get_metrica() == 1,
        inv_x: ui.get_inv_x(),
        inv_y: ui.get_inv_y(),
        rotacao: r(ui.get_rotacao(), 1),
        snap: r(ui.get_snap(), 1),
        snap_suave: ui.get_snap_suave() == 1,
        suav_saida: r(ui.get_suav_saida(), 1),
        meia_vida: ui.get_meia_vida() == 1,
        polling_hz: ui.get_polling(),
        bias: r(ui.get_bias(), 2),
        dim: [r(ui.get_dim_dir(), 2), r(ui.get_dim_cima(), 2), r(ui.get_dim_esq(), 2), r(ui.get_dim_baixo(), 2)],
        dim_diag: r(ui.get_dim_diag(), 2),
        dim_vel: ui.get_dim_vel() == 1,
        mao_escala: r(ui.get_mao_escala(), 3),
        mao_limite: r(ui.get_mao_limite(), 2),
        mao_modo: ui.get_mao_modo(),
        mao_vel: ui.get_mao_vel() == 1,
        mao_suav: ui.get_mao_suav(),
    }
}

/// transições que mexem em mais de um valor: troca de unidade, entrada no modo pontos,
/// curva vertical separada. Devolve true se a interface precisa ser reescrita.
fn ajustar_transicoes(antes: &Conf, c: &mut Conf, xmax: f64) -> bool {
    let mut mudou = false;
    if c.p.pol_s != antes.p.pol_s {
        // mesma curva física: só troca a escala (como o "auto-rescale" do Custom Curve)
        let k = 1000.0 / c.dpi.max(1) as f64;
        let mul = if c.p.pol_s { k } else { 1.0 / k };
        let red = |v: f64, casas: i32| {
            let q = 10f64.powi(casas);
            (v * q).round() / q
        };
        c.p.offset = red(c.p.offset * mul, 2);
        c.p.acel = red(c.p.acel / mul, 4);
        for l in [&mut c.p.pontos, &mut c.p.pontos_v] {
            for pt in l.iter_mut() {
                pt.0 = red(pt.0 * mul, 2);
            }
        }
        mudou = true;
    }
    if c.p.modo == Modo::Pontos && antes.p.modo != Modo::Pontos {
        // os pontos começam copiando a curva que estava valendo
        if c.p.pontos.len() <= 1 {
            let fu = c.p.fator_unidade();
            let sens = antes.p.sens.max(1e-6);
            c.p.pontos = [0.0, 0.08, 0.18, 0.32, 0.5, 0.75]
                .iter()
                .map(|f| {
                    let v = f * xmax;
                    let m = curva::multiplicador(&antes.p, v, false) / sens;
                    (((v * fu) * 100.0).round() / 100.0, (m * 1000.0).round() / 1000.0)
                })
                .collect();
            c.p.pontos.dedup_by(|a, b| (a.0 - b.0).abs() < 1e-6);
        }
        c.p.ganho = false; // como no Custom Curve, os pontos são o multiplicador
        mudou = true;
    }
    mudou
}

/// passo "bonito" (1, 2, 5 × 10^n) para as marcas do eixo
fn passo_bonito(alvo: f64) -> f64 {
    let e = 10f64.powf(alvo.log10().floor());
    for m in [1.0, 2.0, 2.5, 5.0, 10.0] {
        if m * e >= alvo {
            return m * e;
        }
    }
    10.0 * e
}

fn caminho_de(am: &[f64], ymax: f64, w: f64, h: f64) -> String {
    let mut cam = String::with_capacity(am.len() * 16);
    for (i, m) in am.iter().enumerate() {
        let x = i as f64 / (am.len() - 1) as f64 * w;
        let y = h - (m / ymax).min(1.0) * h;
        cam += &format!("{} {:.1} {:.1} ", if i == 0 { "M" } else { "L" }, x, y);
    }
    cam
}

fn atualizar_curva(ui: &JanelaPrincipal, app: &mut App) {
    let c = &app.conf;
    let separada = c.p.vertical_separada();
    if !(c.p.modo == Modo::Pontos && !c.p.pontos_v.is_empty()) {
        app.editando_v = false;
    }
    // eixo x: até ~2 m/s no DPI escolhido
    let xmax = if app.arrastando { app.xmax } else { passo_bonito(c.dpi as f64 * 2.0 / 25.4 / 5.0) * 5.0 };
    let am = curva::amostras(&c.p, xmax, N_PONTOS, false);
    let am_v = if separada { curva::amostras(&c.p, xmax, N_PONTOS, true) } else { vec![] };
    let maior = am.iter().chain(am_v.iter()).cloned().fold(0.0, f64::max);
    let ystep = if maior <= 1.8 { 0.25 } else if maior <= 4.0 { 0.5 } else { passo_bonito(maior / 5.0) };
    let ymax = if app.arrastando {
        app.ymax
    } else {
        (((maior * 1.12) / ystep).ceil().max(1.0) * ystep).max(1.5)
    };
    let ystep = if app.arrastando { passo_bonito(ymax / 6.0) } else { ystep };

    let (w, h) = app.tam;
    let cam = caminho_de(&am, ymax, w, h);
    let area = format!("{cam}L {w:.1} {h:.1} L 0 {h:.1} Z");
    ui.set_caminho_v(if separada { caminho_de(&am_v, ymax, w, h).into() } else { SharedString::new() });

    // pontos de controle da curva em edição
    let mut pts = vec![];
    if c.p.modo == Modo::Pontos {
        let vert = app.editando_v;
        let fu = c.p.fator_unidade();
        let sens = c.p.sens * if vert { c.p.razao_v } else { 1.0 };
        for (i, (x, y)) in c.p.pontos_de(vert).iter().enumerate() {
            let fx = x / fu / xmax;
            if fx <= 1.02 {
                pts.push(PontoUi { x: fx as f32, y: ((y * sens) / ymax).min(1.0) as f32, i: i as i32 });
            }
        }
    }
    if app.modelo_pontos.row_count() == pts.len() {
        for (i, p) in pts.into_iter().enumerate() {
            if app.modelo_pontos.row_data(i).as_ref() != Some(&p) {
                app.modelo_pontos.set_row_data(i, p);
            }
        }
    } else {
        app.modelo_pontos.set_vec(pts);
    }
    ui.set_editando_v(app.editando_v);

    let mut mx = vec![];
    let xs = xmax / 5.0;
    for k in 0..=5 {
        let v = xs * k as f64;
        mx.push(Marca {
            pos: (v / xmax) as f32,
            rotulo: format!("{} c/ms", num(v, if xs < 1.0 { 1 } else { 0 })).into(),
            rotulo2: format!("{} m/s", num(ms_de(v, c.dpi), 2)).into(),
        });
    }
    let mut my = vec![];
    let mut y = 0.0;
    while y <= ymax + 1e-9 {
        my.push(Marca { pos: (y / ymax) as f32, rotulo: format!("{}×", num(y, 2)).into(), rotulo2: SharedString::new() });
        y += ystep;
    }
    ui.set_caminho(cam.into());
    ui.set_area(area.into());
    ui.set_marcas_x(ModelRc::new(VecModel::from(mx)));
    ui.set_marcas_y(ModelRc::new(VecModel::from(my)));

    let a1 = curva::multiplicador(&c.p, c.dpi as f64 / 25.4, false);
    let v1 = if separada { format!(" (V ×{})", num(curva::multiplicador(&c.p, c.dpi as f64 / 25.4, true), 2)) } else { String::new() };
    ui.set_resumo(
        format!(
            "{} · {} · ×{}{} a 1 m/s",
            c.p.modo.nome(),
            if c.p.ganho { "ganho" } else { "legado" },
            num(a1, 2),
            v1
        )
        .into(),
    );
    let off_cms = c.p.offset / c.p.fator_unidade();
    ui.set_offset_ms(format!("≈ {} m/s a {} DPI", num(ms_de(off_cms, c.dpi), 2), c.dpi).into());
    app.xmax = xmax;
    app.ymax = ymax;
    app.amostras = am;
    atualizar_hist(ui, app);
}

fn atualizar_status(ui: &JanelaPrincipal, app: &mut App) {
    let sv = sistema::servico();
    let ligada = sistema::conf_ligada(&app.caminho);
    let est = sistema::ler_estado();

    // mouses: agrupa interfaces do mesmo aparelho
    let mut itens: Vec<MouseItem> = vec![];
    let mut ids: Vec<String> = vec![];
    if let Some(e) = &est {
        for m in &e.mouses {
            if let Some(i) = ids.iter().position(|x| *x == m.vidpid) {
                itens[i].anexado |= m.anexado;
                continue;
            }
            ids.push(m.vidpid.clone());
            itens.push(MouseItem {
                nome: m.nome.clone().into(),
                id: m.vidpid.clone().into(),
                anexado: m.anexado,
                marcado: marcado(&app.conf.lista, &m.vidpid),
                conectado: true,
            });
        }
    }
    for l in &app.conf.lista {
        let curinga_casou = l.ends_with(":*") && ids.iter().any(|i| i.starts_with(&l[..l.len() - 1]));
        if !ids.contains(l) && !curinga_casou {
            ids.push(l.clone());
            let (nome, conectado) = match l.strip_suffix(":*") {
                Some(v) => (format!("Todos os aparelhos do fabricante {v}"), est.is_none()),
                None => ("Mouse desconectado".to_string(), false),
            };
            itens.push(MouseItem { nome: nome.into(), id: l.clone().into(), anexado: false, marcado: true, conectado });
        }
    }
    let n_anex = itens.iter().filter(|m| m.anexado).count();
    ui.set_mouses(ModelRc::new(VecModel::from(itens)));
    app.ids_mouses = ids;

    let appimage = sistema::em_appimage().is_some();
    let (txt, nivel, aviso, botao) = match sv {
        Servico::NaoInstalado => (
            "Serviço não instalado".to_string(),
            2,
            if appimage {
                "O serviço do sistema é quem aplica a curva no mouse. Instale-o para começar."
            } else {
                "O serviço hidaccel não foi encontrado. Instale o pacote hidaccel da sua distribuição."
            }
            .to_string(),
            if appimage { "Instalar serviço" } else { "" },
        ),
        Servico::Parado => (
            "Serviço parado".to_string(),
            1,
            "O serviço está parado, então a curva não está valendo.".to_string(),
            "Iniciar serviço",
        ),
        Servico::Ativo if !ligada => (
            "Serviço ativo".to_string(),
            1,
            "O serviço ainda não está lendo a configuração desta interface.".to_string(),
            "Conectar",
        ),
        Servico::Ativo => {
            let erro = est.as_ref().map(|e| e.config.starts_with("erro")).unwrap_or(false);
            if erro {
                ("Config com erro".to_string(), 2, est.as_ref().unwrap().config.clone(), "")
            } else if !app.conf.ligado {
                ("Ativo · em espera".to_string(), 0, String::new(), "")
            } else if n_anex == 0 {
                ("Ativo · nenhum mouse".to_string(), 1, String::new(), "")
            } else {
                (format!("Ativo · {} mouse{}", n_anex, if n_anex > 1 { "s" } else { "" }), 0, String::new(), "")
            }
        }
    };
    let aviso = app.msg_acao.clone().filter(|_| !aviso.is_empty()).map(|m| format!("{aviso} ({m})")).unwrap_or(aviso);
    ui.set_servico_texto(txt.into());
    ui.set_servico_nivel(nivel);
    ui.set_aviso(aviso.into());
    ui.set_aviso_botao(botao.into());
    ui.set_pode_parar(sv == Servico::Ativo);

    let rodape = match &app.erro_salvar {
        Some(e) => format!("Não consegui salvar: {e}"),
        None => {
            let home = std::env::var("HOME").unwrap_or_default();
            let p = app.caminho.display().to_string();
            let p = if !home.is_empty() && p.starts_with(&home) { format!("~{}", &p[home.len()..]) } else { p };
            format!("Config em {p} · o serviço aplica as mudanças na hora, até com o jogo aberto")
        }
    };
    ui.set_rodape(rodape.into());
}

fn marcado(lista: &[String], vidpid: &str) -> bool {
    lista.iter().any(|l| l == vidpid || (l.ends_with(":*") && vidpid.starts_with(&l[..l.len() - 1])))
}

fn aplicar_preset(c: &mut Conf, i: i32) {
    // valores pensados para 800 DPI, convertidos para o DPI atual
    let k = c.dpi.max(1) as f64 / 800.0;
    let anterior = c.p.clone();
    let (modo, acel, expo, off, cap) = match i {
        1 => (Modo::Natural, 0.06, 2.0, 3.0, 1.5),
        2 => (Modo::Classic, 0.03, 2.5, 2.0, 2.5),
        3 => (Modo::Linear, 0.06, 2.0, 1.0, 3.0),
        _ => (Modo::Linear, 0.02, 2.0, 3.0, 1.5),
    };
    let acel = if modo == Modo::Power { acel } else { acel / k };
    c.p = Parametros {
        modo,
        ganho: true,
        sens: c.p.sens,
        acel: (acel * 10000.0).round() / 10000.0,
        expo,
        offset: (off * k * 2.0).round() / 2.0,
        cap,
        pol_s: false,
        dpi: c.dpi as f64,
        ..anterior
    };
    c.suav = 2.0;
}

fn main() -> Result<(), slint::PlatformError> {
    // renderização por software: mesma aparência, ~4× menos memória que OpenGL
    if std::env::var_os("SLINT_BACKEND").is_none() {
        slint::BackendSelector::new().backend_name("winit".into()).renderer_name("software".into()).select()?;
    }
    let ui = JanelaPrincipal::new()?;
    let caminho = conf::caminho();
    let existe = caminho.exists();
    let conf = conf::carregar(&caminho).unwrap_or_default();
    let app = Rc::new(RefCell::new(App {
        conf,
        caminho,
        ids_mouses: vec![],
        xmax: 1.0,
        ymax: 1.0,
        amostras: vec![],
        tam: (1000.0, 500.0),
        erro_salvar: None,
        msg_acao: None,
        arrastando: false,
        editando_v: false,
        modelo_pontos: Rc::new(VecModel::default()),
        hist_limpo: 0,
    }));
    ui.set_pontos(ModelRc::from(app.borrow().modelo_pontos.clone()));
    ui.set_versao(format!("v{}", env!("CARGO_PKG_VERSION")).into());
    {
        let mut a = app.borrow_mut();
        para_ui(&ui, &a.conf);
        atualizar_curva(&ui, &mut a);
        if !existe {
            // primeira execução: grava a config (desligada) para o serviço poder ler
            let c = a.conf.clone();
            a.erro_salvar = conf::salvar(&a.caminho, &c).err().map(|e| e.to_string());
        }
        atualizar_status(&ui, &mut a);
    }

    // gravação com pequeno atraso enquanto arrasta
    let timer_salvar = Rc::new(slint::Timer::default());
    let agendar = {
        let app = app.clone();
        let timer = timer_salvar.clone();
        let weak = ui.as_weak();
        Rc::new(move || {
            let app = app.clone();
            let weak = weak.clone();
            timer.start(slint::TimerMode::SingleShot, Duration::from_millis(180), move || {
                let mut a = app.borrow_mut();
                let c = a.conf.clone();
                a.erro_salvar = conf::salvar(&a.caminho, &c).err().map(|e| e.to_string());
                if let Some(ui) = weak.upgrade() {
                    atualizar_status(&ui, &mut a);
                }
            });
        })
    };

    ui.on_alterado({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move || {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            let antes = a.conf.clone();
            let mut c = de_ui(&ui, &antes);
            if ui.get_v_separada() && c.p.pontos_v.is_empty() {
                c.p.pontos_v = c.p.pontos.clone();
            }
            if ajustar_transicoes(&antes, &mut c, a.xmax) {
                para_ui(&ui, &c);
            }
            a.conf = c;
            a.editando_v = ui.get_editando_v();
            atualizar_curva(&ui, &mut a);
            drop(a);
            agendar();
        }
    });

    // edição dos pontos no gráfico
    ui.on_ponto_movido({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move |i, fx, fy| {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            a.arrastando = true;
            let (xmax, ymax, vert) = (a.xmax, a.ymax, a.editando_v);
            let p = &mut a.conf.p;
            let fu = p.fator_unidade();
            let sens = (p.sens * if vert { p.razao_v } else { 1.0 }).max(1e-6);
            let l = if vert { &mut p.pontos_v } else { &mut p.pontos };
            let i = i as usize;
            if i >= l.len() {
                return;
            }
            let folga = xmax * fu * 0.004;
            let lo = if i > 0 { l[i - 1].0 + folga } else { 0.0 };
            let hi = if i + 1 < l.len() { l[i + 1].0 - folga } else { f64::MAX };
            let x = (fx.clamp(0.0, 1.0) as f64 * xmax * fu).clamp(lo, hi);
            let y = (fy.clamp(0.0, 1.0) as f64 * ymax / sens).clamp(0.0, 100.0);
            l[i] = ((x * 100.0).round() / 100.0, (y * 1000.0).round() / 1000.0);
            atualizar_curva(&ui, &mut a);
            drop(a);
            agendar();
        }
    });
    ui.on_ponto_solto({
        let app = app.clone();
        let weak = ui.as_weak();
        move || {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            a.arrastando = false;
            atualizar_curva(&ui, &mut a);
        }
    });
    ui.on_ponto_novo({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move |fx, fy| {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            let (xmax, ymax, vert) = (a.xmax, a.ymax, a.editando_v);
            let p = &mut a.conf.p;
            let fu = p.fator_unidade();
            let sens = (p.sens * if vert { p.razao_v } else { 1.0 }).max(1e-6);
            let l = if vert { &mut p.pontos_v } else { &mut p.pontos };
            let x = ((fx.clamp(0.0, 1.0) as f64 * xmax * fu) * 100.0).round() / 100.0;
            let y = ((fy.clamp(0.0, 1.0) as f64 * ymax / sens).min(100.0) * 1000.0).round() / 1000.0;
            if l.len() >= 64 || l.iter().any(|pt| (pt.0 - x).abs() < xmax * fu * 0.01) {
                return;
            }
            l.push((x, y));
            l.sort_by(|a, b| a.0.total_cmp(&b.0));
            atualizar_curva(&ui, &mut a);
            drop(a);
            agendar();
        }
    });
    ui.on_ponto_apagar({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move |i| {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            let vert = a.editando_v;
            let l = if vert { &mut a.conf.p.pontos_v } else { &mut a.conf.p.pontos };
            if l.len() <= 1 || i as usize >= l.len() {
                return;
            }
            l.remove(i as usize);
            atualizar_curva(&ui, &mut a);
            drop(a);
            agendar();
        }
    });

    ui.on_preset({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move |i| {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            let mut c = de_ui(&ui, &a.conf);
            aplicar_preset(&mut c, i);
            para_ui(&ui, &c);
            a.conf = c;
            atualizar_curva(&ui, &mut a);
            drop(a);
            agendar();
        }
    });

    ui.on_restaurar({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move || {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            let c0 = Conf { ligado: a.conf.ligado, todos: a.conf.todos, lista: a.conf.lista.clone(), dpi: a.conf.dpi, ..Conf::default() };
            let mut c = c0;
            aplicar_preset(&mut c, 0);
            c.p.sens = 1.0;
            para_ui(&ui, &c);
            a.conf = c;
            atualizar_curva(&ui, &mut a);
            drop(a);
            agendar();
        }
    });

    ui.on_marcar({
        let app = app.clone();
        let weak = ui.as_weak();
        let agendar = agendar.clone();
        move |i, v| {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            let Some(id) = a.ids_mouses.get(i as usize).cloned() else { return };
            if !v {
                let ids = a.ids_mouses.clone();
                let mut nova = vec![];
                for l in a.conf.lista.drain(..) {
                    if l.ends_with(":*") && id.starts_with(&l[..l.len() - 1]) {
                        nova.extend(ids.iter().filter(|x| x.starts_with(&l[..l.len() - 1]) && !x.ends_with('*')).cloned());
                    } else {
                        nova.push(l);
                    }
                }
                a.conf.lista = nova;
            }
            a.conf.lista.retain(|x| *x != id);
            if v {
                a.conf.lista.push(id);
            }
            atualizar_status(&ui, &mut a);
            drop(a);
            agendar();
        }
    });

    ui.on_valor_em({
        let app = app.clone();
        move |f| {
            let a = app.borrow();
            let v = f as f64 * a.xmax;
            let p = &a.conf.p;
            let m = curva::multiplicador(p, v, false);
            let un = if p.pol_s { format!(" · {} pol/s", num(v * p.fator_unidade(), 1)) } else { String::new() };
            let mv = if p.vertical_separada() { format!(" · V ×{}", num(curva::multiplicador(p, v, true), 3)) } else { String::new() };
            let ef = format!(" · {} DPI efetivo", num(m * a.conf.dpi as f64, 0));
            format!("{} c/ms{} · {} m/s → ×{}{}{}", num(v, 1), un, num(ms_de(v, a.conf.dpi), 2), num(m, 3), mv, ef).into()
        }
    });

    ui.on_tamanho_grafico({
        let app = app.clone();
        let weak = ui.as_weak();
        move |w, h| {
            if w < 10.0 || h < 10.0 {
                return;
            }
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            if a.tam != (w as f64, h as f64) {
                a.tam = (w as f64, h as f64);
                atualizar_curva(&ui, &mut a);
            }
        }
    });

    ui.on_y_em({
        let app = app.clone();
        move |f| {
            let a = app.borrow();
            if a.amostras.is_empty() {
                return 0.0;
            }
            let i = ((f.clamp(0.0, 1.0) as f64) * (N_PONTOS - 1) as f64).round() as usize;
            (a.amostras[i.min(N_PONTOS - 1)] / a.ymax).min(1.0) as f32
        }
    });

    // ações com pkexec rodam numa thread para a janela não travar
    let rodar_acao = {
        let weak = ui.as_weak();
        let app = app.clone();
        Rc::new(move |parar: bool| {
            let ui = weak.unwrap();
            ui.set_ocupado(true);
            let caminho = app.borrow().caminho.clone();
            {
                let a = app.borrow();
                let c = a.conf.clone();
                let _ = conf::salvar(&a.caminho, &c);
            }
            let weak = weak.clone();
            std::thread::spawn(move || {
                let r = if parar { sistema::parar() } else { sistema::ativar(&caminho) };
                let _ = slint::invoke_from_event_loop(move || {
                    if let Some(ui) = weak.upgrade() {
                        ui.set_ocupado(false);
                        ui.invoke_atualizar_agora(r.err().unwrap_or_default().into());
                    }
                });
            });
        })
    };
    ui.on_acao_aviso({
        let f = rodar_acao.clone();
        move || f(false)
    });
    ui.on_parar_servico({
        let f = rodar_acao.clone();
        move || f(true)
    });
    ui.on_atualizar_agora({
        let app = app.clone();
        let weak = ui.as_weak();
        move |erro| {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            a.msg_acao = if erro.is_empty() { None } else { Some(erro.to_string()) };
            atualizar_status(&ui, &mut a);
        }
    });

    ui.on_limpar_hist({
        let app = app.clone();
        let weak = ui.as_weak();
        move || {
            let ui = weak.unwrap();
            let mut a = app.borrow_mut();
            a.hist_limpo = ler_hist().map(|h| h.total).unwrap_or(0);
            atualizar_hist(&ui, &mut a);
        }
    });
    ui.on_hist_alternado({
        let app = app.clone();
        let weak = ui.as_weak();
        move || {
            let ui = weak.unwrap();
            atualizar_hist(&ui, &mut app.borrow_mut());
        }
    });
    let timer_hist = slint::Timer::default();
    {
        let app = app.clone();
        let weak = ui.as_weak();
        timer_hist.start(slint::TimerMode::Repeated, Duration::from_millis(500), move || {
            if let Some(ui) = weak.upgrade() {
                if let Ok(mut a) = app.try_borrow_mut() {
                    atualizar_hist(&ui, &mut a);
                }
            }
        });
    }

    // estado do serviço a cada 1,5 s
    let timer_status = slint::Timer::default();
    {
        let app = app.clone();
        let weak = ui.as_weak();
        timer_status.start(slint::TimerMode::Repeated, Duration::from_millis(1500), move || {
            if let Some(ui) = weak.upgrade() {
                atualizar_status(&ui, &mut app.borrow_mut());
            }
        });
    }

    ui.run()
}
