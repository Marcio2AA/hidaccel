//! Curvas de aceleração — mesma matemática do daemon (daemon/hidaccel.c).

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Modo {
    Linear,
    Classic,
    Natural,
    Power,
}

impl Modo {
    pub fn indice(self) -> i32 {
        match self {
            Modo::Linear => 0,
            Modo::Classic => 1,
            Modo::Natural => 2,
            Modo::Power => 3,
        }
    }
    pub fn de_indice(i: i32) -> Modo {
        match i {
            1 => Modo::Classic,
            2 => Modo::Natural,
            3 => Modo::Power,
            _ => Modo::Linear,
        }
    }
    pub fn nome(self) -> &'static str {
        match self {
            Modo::Linear => "linear",
            Modo::Classic => "classic",
            Modo::Natural => "natural",
            Modo::Power => "power",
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
}

/// ganho (estilo ganho) ou multiplicador (legado), sem a sensibilidade
fn f(p: &Parametros, v: f64) -> f64 {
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
    };
    if p.cap > 0.0 && r > p.cap {
        r = p.cap;
    }
    r
}

/// multiplicador final em `n` velocidades igualmente espaçadas de 0 a `vmax`
pub fn amostras(p: &Parametros, vmax: f64, n: usize) -> Vec<f64> {
    let mut out = Vec::with_capacity(n);
    if !p.ganho {
        for i in 0..n {
            let v = vmax * i as f64 / (n - 1) as f64;
            out.push(f(p, v) * p.sens);
        }
        return out;
    }
    // estilo ganho: saída = integral do ganho; multiplicador = saída / v
    let h = 0.01;
    let mut v = 0.0;
    let mut integral = 0.0;
    let mut fa = f(p, 0.0);
    for i in 0..n {
        let alvo = vmax * i as f64 / (n - 1) as f64;
        while v + h <= alvo {
            let fb = f(p, v + h);
            integral += (fa + fb) * 0.5 * h;
            v += h;
            fa = fb;
        }
        let resto = alvo - v;
        let m = if alvo <= 0.0 {
            f(p, 0.0)
        } else {
            let fb = f(p, alvo);
            (integral + (fa + fb) * 0.5 * resto) / alvo
        };
        out.push(m * p.sens);
    }
    out
}

pub fn multiplicador(p: &Parametros, v: f64) -> f64 {
    if v <= 0.0 {
        return f(p, 0.0) * p.sens;
    }
    *amostras(p, v, 2).last().unwrap()
}

#[cfg(test)]
mod testes {
    use super::*;
    fn base(modo: Modo, ganho: bool) -> Parametros {
        Parametros { modo, ganho, sens: 1.0, acel: 0.1, expo: 2.0, offset: 0.0, cap: 4.0 }
    }
    #[test]
    fn legado_linear_igual_ao_teste_do_daemon() {
        let p = base(Modo::Linear, false);
        assert!((multiplicador(&p, 8.0) - 1.8).abs() < 1e-9);
        assert!((multiplicador(&p, 64.0) - 4.0).abs() < 1e-9);
    }
    #[test]
    fn ganho_linear_tem_formula_fechada() {
        // ganho 1 + a·v (sem cap atingido): mult = 1 + a·v/2
        let mut p = base(Modo::Linear, true);
        p.cap = 0.0;
        assert!((multiplicador(&p, 10.0) - 1.5).abs() < 1e-6);
    }
}
