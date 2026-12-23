//! Curvas de aceleração — mesma matemática do daemon (daemon/hidaccel.c).

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Modo {
    Linear,
    Classic,
    Natural,
    Power,
    Pontos,
}

impl Modo {
    pub fn indice(self) -> i32 {
        match self {
            Modo::Linear => 0,
            Modo::Classic => 1,
            Modo::Natural => 2,
            Modo::Power => 3,
            Modo::Pontos => 4,
        }
    }
    pub fn de_indice(i: i32) -> Modo {
        match i {
            1 => Modo::Classic,
            2 => Modo::Natural,
            3 => Modo::Power,
            4 => Modo::Pontos,
            _ => Modo::Linear,
        }
    }
    pub fn nome(self) -> &'static str {
        match self {
            Modo::Linear => "linear",
            Modo::Classic => "classic",
            Modo::Natural => "natural",
            Modo::Power => "power",
            Modo::Pontos => "pontos",
        }
    }
}

#[derive(Clone, PartialEq, Debug)]
pub struct Parametros {
    pub modo: Modo,
    pub ganho: bool,
    pub sens: f64,
    pub acel: f64,
    pub expo: f64,
    pub offset: f64,
    pub cap: f64,
    /// curva por pontos (velocidade na unidade da curva, multiplicador), ordenada
    pub pontos: Vec<(f64, f64)>,
    /// curva vertical própria; vazia = igual à horizontal
    pub pontos_v: Vec<(f64, f64)>,
    /// depois do último ponto: 0 = reta (limite), 1 = segue a inclinação, 2 = inclinação fixa
    pub cauda: u8,
    pub cauda_incl: f64,
    /// curva em polegadas/s em vez de contagens/ms
    pub pol_s: bool,
    pub dpi: f64,
    /// sensibilidade vertical relativa
    pub razao_v: f64,
}

impl Default for Parametros {
    fn default() -> Self {
        Parametros {
            modo: Modo::Linear,
            ganho: true,
            sens: 1.0,
            acel: 0.02,
            expo: 2.0,
            offset: 3.0,
            cap: 1.5,
            pontos: vec![],
            pontos_v: vec![],
            cauda: 0,
            cauda_incl: 0.0,
            pol_s: false,
            dpi: 800.0,
            razao_v: 1.0,
        }
    }
}

impl Parametros {
    /// contagens/ms → unidade da curva
    pub fn fator_unidade(&self) -> f64 {
        if self.pol_s { 1000.0 / self.dpi.max(1.0) } else { 1.0 }
    }
    /// a curva vertical difere da horizontal?
    pub fn vertical_separada(&self) -> bool {
        self.razao_v != 1.0 || (self.modo == Modo::Pontos && !self.pontos_v.is_empty())
    }
    pub fn pontos_de(&self, vert: bool) -> &Vec<(f64, f64)> {
        if vert && !self.pontos_v.is_empty() { &self.pontos_v } else { &self.pontos }
    }
}

/// tangentes de Fritsch–Carlson (spline cúbica monotônica, igual ao daemon)
pub fn tangentes(p: &[(f64, f64)]) -> Vec<f64> {
    let n = p.len();
    if n < 2 {
        return vec![0.0; n];
    }
    let d: Vec<f64> = (0..n - 1).map(|i| (p[i + 1].1 - p[i].1) / (p[i + 1].0 - p[i].0)).collect();
    let mut t = vec![0.0; n];
    t[0] = d[0];
    t[n - 1] = d[n - 2];
    for i in 1..n - 1 {
        t[i] = if d[i - 1] * d[i] <= 0.0 { 0.0 } else { (d[i - 1] + d[i]) / 2.0 };
    }
    for i in 0..n - 1 {
        if d[i] == 0.0 {
            t[i] = 0.0;
            t[i + 1] = 0.0;
            continue;
        }
        let (a, b) = (t[i] / d[i], t[i + 1] / d[i]);
        let h = a * a + b * b;
        if h > 9.0 {
            let k = 3.0 / h.sqrt();
            t[i] = k * a * d[i];
            t[i + 1] = k * b * d[i];
        }
    }
    t
}

pub fn spline(p: &[(f64, f64)], t: &[f64], cauda: u8, incl: f64, u: f64) -> f64 {
    let n = p.len();
    if n == 0 {
        return 1.0;
    }
    if u <= p[0].0 {
        return p[0].1;
    }
    if u >= p[n - 1].0 {
        let k = match cauda {
            0 => return p[n - 1].1,
            1 => t[n - 1],
            _ => incl,
        };
        return (p[n - 1].1 + k * (u - p[n - 1].0)).max(0.0);
    }
    let (mut a, mut b) = (0, n - 1);
    while b - a > 1 {
        let m = (a + b) / 2;
        if p[m].0 <= u { a = m } else { b = m }
    }
    let h = p[b].0 - p[a].0;
    let s = (u - p[a].0) / h;
    let (s2, s3) = (s * s, s * s * s);
    let r = (2.0 * s3 - 3.0 * s2 + 1.0) * p[a].1
        + (s3 - 2.0 * s2 + s) * h * t[a]
        + (-2.0 * s3 + 3.0 * s2) * p[b].1
        + (s3 - s2) * h * t[b];
    r.max(0.0)
}

/// ganho (estilo ganho) ou multiplicador (legado), sem a sensibilidade; v em contagens/ms
fn f(p: &Parametros, tg: &[f64], vert: bool, v: f64) -> f64 {
    let v = v * p.fator_unidade();
    if p.modo == Modo::Pontos {
        let pts = p.pontos_de(vert);
        if pts.is_empty() {
            return 1.0;
        }
        return spline(pts, tg, p.cauda, p.cauda_incl, v);
    }
    let x = (v - p.offset).max(0.0);
    let mut r = match p.modo {
        Modo::Linear => 1.0 + p.acel * x,
        Modo::Classic => 1.0 + (p.acel * x).powf(p.expo - 1.0),
        Modo::Natural => {
            let lim = if p.cap > 1.0 { p.cap } else { 2.0 };
            return lim - (lim - 1.0) * (-p.acel * x).exp();
        }
        Modo::Power => {
            if v <= 0.0 {
                return if p.cap > 0.0 { p.cap } else { 1.0 };
            }
            let mut r = (p.acel * v).powf(p.expo);
            if p.cap > 0.0 && r < p.cap {
                r = p.cap;
            }
            return r;
        }
        Modo::Pontos => unreachable!(),
    };
    if p.cap > 0.0 && r > p.cap {
        r = p.cap;
    }
    r
}

/// multiplicador final em `n` velocidades igualmente espaçadas de 0 a `vmax`
pub fn amostras(p: &Parametros, vmax: f64, n: usize, vert: bool) -> Vec<f64> {
    let tg = tangentes(p.pontos_de(vert));
    let tg = &tg[..];
    let sens = p.sens * if vert { p.razao_v } else { 1.0 };
    let mut out = Vec::with_capacity(n);
    if !p.ganho {
        for i in 0..n {
            let v = vmax * i as f64 / (n - 1) as f64;
            out.push(f(p, tg, vert, v) * sens);
        }
        return out;
    }
    // estilo ganho: saída = integral do ganho; multiplicador = saída / v
    let h = 0.01;
    let mut v = 0.0;
    let mut integral = 0.0;
    let mut fa = f(p, tg, vert, 0.0);
    for i in 0..n {
        let alvo = vmax * i as f64 / (n - 1) as f64;
        while v + h <= alvo {
            let fb = f(p, tg, vert, v + h);
            integral += (fa + fb) * 0.5 * h;
            v += h;
            fa = fb;
        }
        let resto = alvo - v;
        let m = if alvo <= 0.0 {
            f(p, tg, vert, 0.0)
        } else {
            let fb = f(p, tg, vert, alvo);
            (integral + (fa + fb) * 0.5 * resto) / alvo
        };
        out.push(m * sens);
    }
    out
}

pub fn multiplicador(p: &Parametros, v: f64, vert: bool) -> f64 {
    *amostras(p, v.max(1e-9), 2, vert).last().unwrap()
}

#[cfg(test)]
mod testes {
    use super::*;
    fn base(modo: Modo, ganho: bool) -> Parametros {
        Parametros { modo, ganho, sens: 1.0, acel: 0.1, expo: 2.0, offset: 0.0, cap: 4.0, ..Parametros::default() }
    }
    #[test]
    fn legado_linear_igual_ao_teste_do_daemon() {
        let p = base(Modo::Linear, false);
        assert!((multiplicador(&p, 8.0, false) - 1.8).abs() < 1e-9);
        assert!((multiplicador(&p, 64.0, false) - 4.0).abs() < 1e-9);
    }
    #[test]
    fn ganho_linear_tem_formula_fechada() {
        // ganho 1 + a·v (sem cap atingido): mult = 1 + a·v/2
        let mut p = base(Modo::Linear, true);
        p.cap = 0.0;
        assert!((multiplicador(&p, 10.0, false) - 1.5).abs() < 1e-6);
    }
    #[test]
    fn pontos_igual_ao_teste_do_daemon() {
        let mut p = base(Modo::Pontos, false);
        p.pontos = vec![(0.0, 1.0), (4.0, 1.0), (8.0, 3.0)];
        assert!((multiplicador(&p, 1.0, false) - 1.0).abs() < 1e-9);
        assert!((multiplicador(&p, 8.0, false) - 3.0).abs() < 1e-9);
        assert!((multiplicador(&p, 30.0, false) - 3.0).abs() < 1e-9);
        p.cauda = 1;
        assert!((multiplicador(&p, 16.0, false) - 7.0).abs() < 1e-9);
        p.cauda = 2;
        p.cauda_incl = 0.25;
        assert!((multiplicador(&p, 16.0, false) - 5.0).abs() < 1e-9);
        // spline monotônica: nunca passa do ponto entre 4 e 8
        for i in 0..=40 {
            let m = multiplicador(&p, 4.0 + i as f64 * 0.1, false);
            assert!((1.0..=3.0).contains(&m));
        }
    }
    #[test]
    fn pol_s_e_vertical() {
        let mut p = base(Modo::Pontos, false);
        p.pontos = vec![(0.0, 1.0), (8.0, 1.0), (16.0, 3.0)];
        p.pol_s = true;
        p.dpi = 500.0;
        assert!((multiplicador(&p, 8.0, false) - 3.0).abs() < 1e-9);
        p.razao_v = 0.5;
        assert!((multiplicador(&p, 8.0, true) - 1.5).abs() < 1e-9);
        p.pontos_v = vec![(0.0, 2.0)];
        assert!((multiplicador(&p, 8.0, true) - 1.0).abs() < 1e-9);
    }
}
