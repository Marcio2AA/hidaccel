// hidaccel-gui — interface gráfica do hidaccel

mod conf;
mod curva;
mod sistema;

use conf::Conf;
use curva::{Modo, Parametros};
use sistema::Servico;
use slint::{ModelRc, SharedString, VecModel};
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
            ganho: ui.get_estilo() == 0,
            sens: r(ui.get_sens(), 3),
            acel: r(ui.get_acel(), 4),
            expo: r(ui.get_expo(), 2),
            offset: r(ui.get_offset(), 2),
            cap: r(ui.get_cap(), 2),
        },
        suav: r(ui.get_suav(), 1),
        dpi: ui.get_dpi(),
    }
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

fn atualizar_curva(ui: &JanelaPrincipal, app: &mut App) {
    let c = &app.conf;
    // eixo x: até ~2 m/s no DPI escolhido
    let xmax = passo_bonito(c.dpi as f64 * 2.0 / 25.4 / 5.0) * 5.0;
    let am = curva::amostras(&c.p, xmax, N_PONTOS);
    let maior = am.iter().cloned().fold(0.0, f64::max);
    let ystep = if maior <= 1.8 { 0.25 } else if maior <= 4.0 { 0.5 } else { passo_bonito(maior / 5.0) };
    let ymax = ((maior * 1.12) / ystep).ceil().max(1.0) * ystep;
    let ymax = ymax.max(1.5);

    let (w, h) = app.tam;
    let mut cam = String::with_capacity(N_PONTOS * 16);
    for (i, m) in am.iter().enumerate() {
        let x = i as f64 / (N_PONTOS - 1) as f64 * w;
        let y = h - (m / ymax).min(1.0) * h;
        cam += &format!("{} {:.1} {:.1} ", if i == 0 { "M" } else { "L" }, x, y);
    }
    let area = format!("{cam}L {w:.1} {h:.1} L 0 {h:.1} Z");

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

    let a1 = curva::multiplicador(&c.p, c.dpi as f64 / 25.4);
    ui.set_resumo(
        format!(
            "{} · {} · ×{} a 1 m/s",
            c.p.modo.nome(),
            if c.p.ganho { "ganho" } else { "legado" },
            num(a1, 2)
        )
        .into(),
    );
    ui.set_offset_ms(format!("≈ {} m/s a {} DPI", num(ms_de(c.p.offset, c.dpi), 2), c.dpi).into());
    app.xmax = xmax;
    app.ymax = ymax;
    app.amostras = am;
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
    let (modo, acel, expo, off, cap) = match i {
        1 => (Modo::Natural, 0.06, 2.0, 3.0, 1.5),
        2 => (Modo::Classic, 0.03, 2.5, 2.0, 2.5),
        3 => (Modo::Linear, 0.06, 2.0, 1.0, 3.0),
        _ => (Modo::Linear, 0.02, 2.0, 3.0, 1.5),
    };
    let acel = if modo == Modo::Power { acel } else { acel / k };
    c.p = Parametros { modo, ganho: true, sens: c.p.sens, acel: (acel * 10000.0).round() / 10000.0, expo, offset: (off * k * 2.0).round() / 2.0, cap };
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
    }));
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
            a.conf = de_ui(&ui, &a.conf);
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
            let m = curva::multiplicador(&a.conf.p, v);
            format!("{} c/ms · {} m/s → ×{}", num(v, 1), num(ms_de(v, a.conf.dpi), 2), num(m, 3)).into()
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
