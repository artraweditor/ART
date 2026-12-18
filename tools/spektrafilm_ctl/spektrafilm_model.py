#!/usr/bin/env python3
#
# Data loading and numpy reference model for spektrafilm.ctl, the ART CTL
# port of the per-pixel core of the spektrafilm film simulation (as
# implemented by negs, https://github.com/noahhaasis/negs, a Rust port of
# https://github.com/andreavolpato/spektrafilm). Spatial and stochastic
# effects (grain, halation, diffusion, blur, DIR coupler diffusion, glare)
# are not modelled.
#
# The model mirrors the negs CPU pipeline with these settings: spectral
# upsampling with a reflectance LUT (athanor2026beta2 by default), CAT16
# input adaptation, input gamut compression as baked into the tc LUT by
# negs, neutral print filters from the negs database, print exposure
# compensation on, auto exposure off, output gamut compression off, scanner
# white/black correction off, input and output in linear ITU-R BT.2020.
#
# Data comes from a negs installation: the profiles and presets in its data
# directory, the spectral-upsampling tc LUT of each film (extracted by
# running the negs command line with SPEKTRAFILM_DUMP_TC_LUT), and the
# constants compiled into negs (spektrafilm_constants.json, see
# spektrafilm_extract_constants.py).

import json
import math
import os
import subprocess
import tempfile
import tomllib

import numpy

NEGS_APP = '/Applications/Negs.app'
DEFAULT_NEGS_BIN = os.path.join(NEGS_APP, 'Contents/MacOS/spektrafilm-f64')
DEFAULT_NEGS_DATA = os.path.join(NEGS_APP, 'Contents/Resources/data')
DEFAULT_METHOD = 'athanor2026beta2'

HERE = os.path.dirname(os.path.abspath(__file__))

SIGMA_FLOOR = 0.05  # print_morph.rs
DEFAULT_NEUTRAL_PRINT_FILTERS = (0.0, 50.0, 50.0)  # neutral_filters.rs
ENLARGER_ILLUMINANT = 'TH-KG3'

# DirCouplersParams schema defaults (params.rs)
SCHEMA_DIR = {
    'gamma_samelayer_rgb': [0.341, 0.324, 0.273],
    'gamma_interlayer_r_to_gb': [0.355, 0.305],
    'gamma_interlayer_g_to_rb': [0.154, 0.358],
    'gamma_interlayer_b_to_rg': [0.171, 0.225],
}


def nan_array(v):
    return numpy.array(v, dtype=numpy.float64)


_erf = numpy.vectorize(math.erf, otypes=[numpy.float64])
_erfc = numpy.vectorize(math.erfc, otypes=[numpy.float64])


def norm_cdf(a):
    return 0.5 * _erfc(-numpy.asarray(a) / math.sqrt(2.0))


# ---------------------------------------------------------------------------
# colour helpers
# ---------------------------------------------------------------------------

def von_kries(src_white, dst_white, fwd, inv):
    fwd = numpy.asarray(fwd)
    inv = numpy.asarray(inv)
    gain = (fwd @ dst_white) / (fwd @ src_white)
    return inv @ numpy.diag(gain) @ fwd


def xy_to_xyz(x, y):
    return numpy.array([x / y, 1.0, (1.0 - x - y) / y])


def dichroic_filters(wavelengths):
    """enlarger.rs: dichroic_filters_f64, columns are C, M, Y"""
    edges = [516.0, 500.0, 610.0, 607.0]
    transitions = [12.0, 8.0, 8.0, 8.0]
    res = numpy.zeros((len(wavelengths), 3))
    for i, wl in enumerate(wavelengths):
        res[i, 2] = math.erf((wl - edges[0]) / transitions[0]) / 2 + 0.5
        if wl <= 550.0:
            res[i, 1] = -math.erf((wl - edges[1]) / transitions[1]) / 2 + 0.5
        else:
            res[i, 1] = math.erf((wl - edges[2]) / transitions[2]) / 2 + 0.5
        res[i, 0] = -math.erf((wl - edges[3]) / transitions[3]) / 2 + 0.5
    return res


def mitchell(t):
    B = C = 1.0 / 3.0
    x = numpy.abs(t)
    r1 = ((12 - 9 * B - 6 * C) * x ** 3 + (-18 + 12 * B + 6 * C) * x ** 2
          + (6 - 2 * B)) / 6
    r2 = ((-B - 6 * C) * x ** 3 + (6 * B + 30 * C) * x ** 2
          + (-12 * B - 48 * C) * x + (8 * B + 24 * C)) / 6
    return numpy.where(x < 1, r1, numpy.where(x < 2, r2, 0.0))


def bicubic_mitchell(lut, x, y):
    """lut.rs: bicubic_2d_widened_into, lut is (n, n, 3), x and y are
    arrays of grid coordinates"""
    n0, n1 = lut.shape[:2]
    xf = numpy.clip(x, 0, n0 - 1)
    yf = numpy.clip(y, 0, n1 - 1)
    xi = numpy.where(xf >= n0 - 1, n0 - 2, numpy.floor(xf)).astype(int)
    yi = numpy.where(yf >= n1 - 1, n1 - 2, numpy.floor(yf)).astype(int)
    fx = xf - xi
    fy = yf - yi

    def reflect(i, n):
        return numpy.where(i < 0, -i, numpy.where(i >= n, 2 * (n - 1) - i, i))

    res = numpy.zeros(numpy.shape(x) + (lut.shape[2],))
    wsum = numpy.zeros(numpy.shape(x))
    for i in range(4):
        wx = mitchell(fx + 1 - i)
        ix = reflect(xi + i - 1, n0)
        for j in range(4):
            wy = mitchell(fy + 1 - j)
            iy = reflect(yi + j - 1, n1)
            w = wx * wy
            wsum += w
            res += w[..., None] * lut[ix, iy]
    return res / wsum[..., None]


def catmull_rom_weights(t):
    t2 = t * t
    t3 = t2 * t
    return [
        0.5 * (-t3 + 2 * t2 - t),
        0.5 * (3 * t3 - 5 * t2 + 2),
        0.5 * (-3 * t3 + 4 * t2 + t),
        0.5 * (t3 - t2),
    ]


def bicubic_catmull_rom(lut, x, y):
    """interpolating bicubic lookup with clamped edges, as done by the CTL"""
    n = lut.shape[0]
    xf = numpy.clip(x, 0, n - 1)
    yf = numpy.clip(y, 0, n - 1)
    xi = numpy.minimum(numpy.floor(xf).astype(int), n - 2)
    yi = numpy.minimum(numpy.floor(yf).astype(int), n - 2)
    wx = catmull_rom_weights(xf - xi)
    wy = catmull_rom_weights(yf - yi)
    res = numpy.zeros(numpy.shape(x) + (lut.shape[2],))
    for i in range(4):
        ix = numpy.clip(xi + i - 1, 0, n - 1)
        for j in range(4):
            iy = numpy.clip(yi + j - 1, 0, n - 1)
            res += (wx[i] * wy[j])[..., None] * lut[ix, iy]
    return res


def bilinear(lut, x, y):
    """bilinear lookup in lut (N, N, C) at fractional indices x, y"""
    n = lut.shape[0]
    ix = numpy.clip(numpy.floor(x).astype(int), 0, n - 2)
    iy = numpy.clip(numpy.floor(y).astype(int), 0, n - 2)
    ax = (x - ix)[:, None]
    ay = (y - iy)[:, None]
    return ((1 - ax) * ((1 - ay) * lut[ix, iy] + ay * lut[ix, iy + 1])
            + ax * ((1 - ay) * lut[ix + 1, iy] + ay * lut[ix + 1, iy + 1]))


def xy_to_tc(x, y):
    tx = (1.0 - x) ** 2
    ty = y / numpy.maximum(1.0 - x, 1e-10)
    return numpy.clip(tx, 0, 1), numpy.clip(ty, 0, 1)


def adapted_xyz_to_tc_b(xyz, white):
    """spectral.rs: adapted_xyz_to_tc_b with guard = true. xyz is (N, 3)"""
    xyz = numpy.asarray(xyz, dtype=numpy.float64)
    b = xyz.sum(axis=-1)
    w = numpy.asarray(white) / numpy.sum(white)
    d = numpy.maximum(b, 1e-10)
    c = xyz / d[:, None]
    x = c[:, 0].copy()
    y = c[:, 1].copy()
    neg = (xyz < 0).any(axis=1) & (b > 0)
    if neg.any():
        bb = numpy.where(b > 0, b, 1.0)
        cc = xyz / bb[:, None]
        t = numpy.ones(len(b))
        for i in range(3):
            m = cc[:, i] < 0
            with numpy.errstate(divide='ignore', invalid='ignore'):
                ti = w[i] / (w[i] - cc[:, i])
            t = numpy.where(m, numpy.minimum(t, ti), t)
        x = numpy.where(neg, w[0] + t * (cc[:, 0] - w[0]), x)
        y = numpy.where(neg, w[1] + t * (cc[:, 1] - w[1]), y)
    dark = ~(numpy.isfinite(b) & (b > 0))
    x = numpy.where(dark, w[0], x)
    y = numpy.where(dark, w[1], y)
    b = numpy.where(dark, 0.0, b)
    tx, ty = xy_to_tc(x, y)
    return tx, ty, b


def interp_curves(x, le, curves):
    """per-channel numpy.interp with clamping, x is (N, 3)"""
    return numpy.stack([numpy.interp(x[:, c], le, curves[:, c])
                        for c in range(3)], axis=1)


# ---------------------------------------------------------------------------
# data
# ---------------------------------------------------------------------------

class Stock:
    pass


class NegsData:
    def __init__(self, data_dir=DEFAULT_NEGS_DATA, negs_bin=DEFAULT_NEGS_BIN,
                 method=DEFAULT_METHOD, cache_dir=None):
        self.data_dir = data_dir
        self.negs_bin = negs_bin
        self.method = method
        self.cache_dir = cache_dir
        with open(os.path.join(HERE, 'spektrafilm_constants.json')) as f:
            self.k = json.load(f)
        self.wavelengths = numpy.array(self.k['wavelengths'], dtype=float)
        self.cmf = numpy.stack([nan_array(self.k['cmf'][c]) for c in 'XYZ'],
                               axis=1)
        self.illuminants = {n: nan_array(v)
                            for n, v in self.k['illuminants'].items()}
        self.dichroics = dichroic_filters(self.wavelengths)
        with open(os.path.join(data_dir, 'filters',
                               'neutral_print_filters.json')) as f:
            self.neutral_db = json.load(f)
        with open(os.path.join(data_dir, 'presets', 'couplers.toml'),
                  'rb') as f:
            self.couplers = tomllib.load(f)
        self._profiles = {}
        self._tc = {}
        cs = self.k['colourspaces']
        self.bt2020 = {k: numpy.array(v) for k, v in
                       cs['ITU-R BT.2020'].items()}
        self.srgb = {k: numpy.array(v) for k, v in cs['sRGB'].items()}

    # -- profiles

    def profile(self, name):
        p = self._profiles.get(name)
        if p is None:
            with open(os.path.join(self.data_dir, 'profiles',
                                   name + '.json')) as f:
                p = json.load(f)
            self._profiles[name] = p
        return p

    def stock(self, name):
        p = self.profile(name)
        d = p['data']
        s = Stock()
        s.name = name
        s.title = p['info'].get('name', name)
        s.info = p['info']
        s.positive = p['info']['type'] == 'positive'
        s.log_exposure = nan_array(d['log_exposure'])
        s.channel_density = nan_array(d['channel_density'])
        s.base_density = nan_array(d['base_density'])
        s.sensitivity = numpy.nan_to_num(10.0 ** nan_array(d['log_sensitivity']),
                                         nan=0.0)
        m = d['density_curves_model']
        assert m['model_type'] in ('cdfs', 'norm_cdfs'), m['model_type']
        s.model = {k: nan_array(m[k]) for k in ('centers', 'amplitudes',
                                                 'sigmas')}
        assert s.model['centers'].shape == (3, 3), name
        s.reference_illuminant = p['info']['reference_illuminant']
        s.viewing_illuminant = p['info']['viewing_illuminant']
        s.usage = p['info'].get('use', '')
        s.bw = p['info'].get('channel_model', 'color') == 'bw'
        return s

    def dir_gammas(self, stock):
        """couplers_presets.rs: apply_couplers_preset"""
        res = dict(SCHEMA_DIR)
        merged = {}

        def merge(t):
            # later tables (cine branch, then the stock) override earlier
            # ones, as the inserts into the same map in negs do
            for k, v in (t or {}).items():
                if k in SCHEMA_DIR:
                    merged[k] = v

        cm = 'bw' if stock.bw else 'color'
        pol = 'positive' if stock.positive else 'negative'
        defaults = self.couplers.get('defaults', {}).get(cm, {}).get(pol)
        merge(defaults)
        if cm == 'color' and pol == 'negative' and stock.usage == 'cine':
            branch = 'tungsten' if stock.reference_illuminant.upper()\
                .startswith('T') else 'daylight'
            merge((defaults or {}).get('cine', {}).get(branch))
        merge(self.couplers.get(stock.name))
        res.update(merged)
        return res

    def neutral_filters(self, paper, film):
        try:
            return tuple(self.neutral_db[paper][ENLARGER_ILLUMINANT][film])
        except KeyError:
            return DEFAULT_NEUTRAL_PRINT_FILTERS

    # -- tc LUT

    def tc_lut(self, film):
        lut = self._tc.get(film)
        if lut is not None:
            return lut
        cache = None
        if self.cache_dir:
            os.makedirs(self.cache_dir, exist_ok=True)
            cache = os.path.join(self.cache_dir,
                                 f'tc_{self.method}_{film}.npy')
            if os.path.exists(cache):
                lut = numpy.load(cache)
        if lut is None:
            lut = self._extract_tc_lut(film)
            if cache:
                numpy.save(cache, lut)
        self._tc[film] = lut
        return lut

    def _extract_tc_lut(self, film):
        import tifffile
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, 'in.tif')
            tifffile.imwrite(img, numpy.full((1, 1, 3), 0.184,
                                             dtype=numpy.float32))
            params = os.path.join(tmp, 'params.json')
            with open(params, 'w') as f:
                json.dump(self.negs_params({'film': film}), f)
            dump = os.path.join(tmp, 'tc.bin')
            env = dict(os.environ)
            env['SPEKTRAFILM_BACKEND'] = 'cpu'
            env['SPEKTRAFILM_DUMP_TC_LUT'] = dump
            cmd = [self.negs_bin, 'process', img,
                   '-o', os.path.join(tmp, 'out.tif'),
                   '--film', film, '--scan-film', '--params', params,
                   '--data-dir', self.data_dir]
            res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True)
            if res.returncode != 0 or not os.path.exists(dump):
                raise RuntimeError(f'negs failed for {film}:\n{res.stdout}')
            data = numpy.fromfile(dump, dtype=numpy.float64)
        n = int(round(math.sqrt(data.size / 3)))
        assert n * n * 3 == data.size
        return data.reshape(n, n, 3)

    # -- negs parameters equivalent to a set of options

    def negs_params(self, opts):
        o = Options(opts)
        return {
            'camera': {
                'auto_exposure': False,
                'exposure_compensation_ev': o.ev,
            },
            'enlarger': {
                'lens_blur': 0,
                'm_filter_shift': o.m_shift,
                'y_filter_shift': o.y_shift,
                'print_exposure': o.print_exposure,
                'print_exposure_compensation': True,
                'preflash_exposure': o.preflash_exposure,
                'preflash_y_filter_shift': o.preflash_y_shift,
                'preflash_m_filter_shift': o.preflash_m_shift,
            },
            'scanner': {'lens_blur': 0, 'unsharp_mask': [0.0, 0.0]},
            'film_render': {
                'grain': {'active': False},
                'halation': {'active': False},
                'glare': {'active': False},
                'dir_couplers': {
                    'active': o.dir_amount > 0,
                    'amount': o.dir_amount,
                    'diffusion_size_um': 0,
                },
                'density_curves_morph': {
                    'active': o.film_gamma != 1.0,
                    'gamma_factor': o.film_gamma,
                },
            },
            'print_render': {
                'glare': {'active': False},
                'density_curves_morph': {
                    'active': o.print_gamma != 1.0,
                    'gamma_factor': o.print_gamma,
                },
            },
            'io': {
                'crop': False,
                'upscale_factor': 1.0,
                'input_cctf_decoding': False,
                'output_cctf_encoding': False,
                'input_color_space': 'ITU-R BT.2020',
                'output_color_space': 'ITU-R BT.2020',
                'output_gamut_compress': {'algorithm': 'off'},
            },
            'settings': {
                'use_enlarger_lut': False,
                'use_scanner_lut': False,
                'rgb_to_raw_method': self.method,
            },
        }

    # -- matrices

    def front_white(self):
        """the white of the scene illuminant of the reflectance LUT (D65)"""
        return numpy.array(self.k['illuminant_xyz']['D65'])

    def input_matrix(self, cs):
        """RGB -> CAT16-adapted XYZ, and the adapted white"""
        adapt = von_kries(cs['whitepoint_xyz'], self.front_white(),
                          self.k['cat16'], self.k['cat16_inverse'])
        m = adapt @ cs['rgb_to_xyz']
        white = adapt @ (cs['rgb_to_xyz'] @ numpy.ones(3))
        return m, white

    def scan_setup(self, stock):
        """normalization, and the matrix from viewed XYZ to output BT.2020"""
        illum = self.illuminants[stock.viewing_illuminant]
        norm = numpy.sum(illum * self.cmf[:, 1])
        xyz = (illum @ self.cmf) / norm
        vx, vy = xyz[0] / xyz.sum(), xyz[1] / xyz.sum()
        white = xy_to_xyz(vx, vy)
        cat = von_kries(white, self.bt2020['whitepoint_xyz'],
                        self.k['cat02'], self.k['cat02_inverse'])
        return illum, norm, self.bt2020['xyz_to_rgb'] @ cat

    def enlarger_illuminant(self, c, m, y):
        t = 10.0 ** (-numpy.array([c, m, y]) / 100.0)
        dimmed = 1.0 - (1.0 - self.dichroics) * (1.0 - t[None, :])
        return self.illuminants[ENLARGER_ILLUMINANT] * dimmed.prod(axis=1)


class Options:
    defaults = {
        'film': 'kodak_portra_400',
        'paper': 'kodak_portra_endura',  # None: scan the film
        'input_gain': 0.0,
        'ev': 0.0,
        'print_exposure': 1.0,
        'y_shift': 0.0,
        'm_shift': 0.0,
        'dir_amount': 1.0,
        'film_gamma': 1.0,
        'print_gamma': 1.0,
        'preflash_exposure': 0.0,
        'preflash_y_shift': 0.0,
        'preflash_m_shift': 0.0,
        'output_black_offset': 0.0,
        'auto_ym_shifts': False,
    }

    def __init__(self, opts=None):
        d = dict(self.defaults)
        d.update(opts or {})
        self.__dict__.update(d)


# ---------------------------------------------------------------------------
# reference model
# ---------------------------------------------------------------------------

def eval_curves(stock, gamma):
    """print_morph.rs: morph_density_curves (developer_exhaustion = 0),
    evaluated on the profile's log_exposure grid"""
    m = stock.model
    le = stock.log_exposure
    res = numpy.zeros((len(le), 3))
    for c in range(3):
        ctr = m['centers'][c].copy()
        sig = m['sigmas'][c].copy()
        if gamma != 1.0:
            ctr = ctr / gamma
            sig = numpy.maximum(sig / gamma, SIGMA_FLOOR)
        for l in range(len(ctr)):
            z = (le - ctr[l]) / sig[l]
            if stock.positive:
                z = -z
            res[:, c] += m['amplitudes'][c][l] * norm_cdf(z)
    return res


def langmuir(x, k, x_ref):
    return x * (k + x_ref) / (k + x)


class DirModel:
    """couplers.rs: DirCouplersModel (non-spatial part)"""

    def __init__(self, data, stock, norm_curves, amount):
        g = data.dir_gammas(stock)
        m = numpy.zeros((3, 3))
        s = g['gamma_samelayer_rgb']
        m[0, 0], m[1, 1], m[2, 2] = s
        m[0, 1], m[0, 2] = g['gamma_interlayer_r_to_gb']
        m[1, 0], m[1, 2] = g['gamma_interlayer_g_to_rb']
        m[2, 0], m[2, 1] = g['gamma_interlayer_b_to_rg']
        self.matrix_unit = m
        self.matrix = m * amount
        self.positive = stock.positive
        dmax = numpy.nanmax(norm_curves, axis=0)
        self.dmax = dmax
        kd = numpy.ones(3)  # langmuir_donor_k_rgb default
        kr = numpy.ones(3)  # langmuir_receiver_k_rgb default
        donor_xref = 0.5 * dmax
        if stock.positive:
            self.donor = None
            c_ref = donor_xref @ m
            self.receiver = (kr * 2.0 * c_ref, c_ref)
        else:
            self.donor = (kd * dmax, donor_xref)
            self.receiver = None
        self.curves_0 = self.curves_before_dir(norm_curves,
                                               stock.log_exposure)

    def _correction(self, density):
        silver = density
        if self.positive:
            silver = self.dmax - silver
        if self.donor is not None:
            silver = langmuir(silver, *self.donor)
        corr = silver @ self.matrix
        if self.receiver is not None:
            corr = langmuir(corr, *self.receiver)
        return corr

    def curves_before_dir(self, curves, le):
        amt = self._correction(curves)
        res = numpy.zeros_like(curves)
        for c in range(3):
            shifted = le - amt[:, c]
            if self.positive:
                res[:, c] = -numpy.interp(le, shifted, -curves[:, c])
            else:
                res[:, c] = numpy.interp(le, shifted, curves[:, c])
        return res

    def apply(self, density, log_raw, le):
        corrected = log_raw - self._correction(density)
        return interp_curves(corrected, le, self.curves_0)


def tc_lookup_exact(lut, tx, ty):
    n = lut.shape[0]
    return bicubic_mitchell(lut, tx * (n - 1), ty * (n - 1))


class Model:
    """numpy reference of the negs pipeline. tc_lookup(film, tx, ty) can
    be replaced to test approximations of the tc LUT"""

    def __init__(self, data):
        self.data = data
        self.tc_lookup = lambda film, tx, ty: tc_lookup_exact(
            data.tc_lut(film), tx, ty)
        # use the uniform log exposure grid of the CTL instead of the
        # values stored in the profiles (they differ by < 1e-6)
        self.uniform_grid = False
        # approximation of the spectral sums (as in the CTL): None (exact)
        # or a SpectralApprox
        self.approx = None

    def spectral_sum(self, dens, cd, base, illum, m, key, filters=None):
        """sum over wavelengths of 10^-(dens . cd + base) * illum * m, with
        the wavelengths without data dropped. dens: (N, 3), cd: (W, 3),
        base and illum: (W,), m: (W, K). key identifies the sum for the
        approximation: ('print', film, paper) or ('scan', stock)"""
        if self.approx is None:
            spectral = dens @ cd.T + base
            light = numpy.nan_to_num(10.0 ** (-spectral) * illum, nan=0.0)
            return light @ m
        X, lam = self.approx.get(key)
        if key[0] == 'print':
            # weights for each of the 8 filter terms of the enlarger light
            lam = numpy.einsum('s,ksc->kc', filter_coefficients(*filters), lam)
        return (10.0 ** (-(dens @ X.T))) @ lam

    def film_raw(self, film, rgb, cs):
        m, white = self.data.input_matrix(cs)
        xyz = rgb @ m.T
        tx, ty, b = adapted_xyz_to_tc_b(xyz, white)
        return self.tc_lookup(film, tx, ty) * b[:, None]

    def print_exposure_factor(self, film, curves, illum, sens, ev, paper,
                              filters):
        d = self.data
        scale = 2.0 ** ev
        raw = self.film_raw(film.name, numpy.full((1, 3), 0.184 * scale),
                            d.srgb)[0]
        log_raw = numpy.log10(raw + 1e-10)
        cmy = interp_curves(log_raw[None, :], film.log_exposure, curves)
        raw = self.spectral_sum(cmy, film.channel_density, film.base_density,
                                illum, sens, ('print', film.name, paper),
                                filters)[0]
        return 1.0 / math.exp(numpy.mean(numpy.log(numpy.maximum(raw, 1e-10))))

    def film_stage(self, o, rgb, stages):
        """expose and develop: returns (film stock, unnormalized curves,
        film density)"""
        d = self.data
        film = self.stock(o.film)
        raw = self.film_raw(o.film, rgb, d.bt2020)
        stages['film_raw'] = raw
        log_raw = numpy.log10(numpy.maximum(raw, 0) + 1e-10)
        stages['film_log_raw'] = log_raw
        curves = eval_curves(film, o.film_gamma)
        norm_curves = curves - numpy.nanmin(curves, axis=0)
        density = interp_curves(log_raw, film.log_exposure, norm_curves)
        if o.dir_amount > 0:
            dm = DirModel(d, film, norm_curves, o.dir_amount)
            density = dm.apply(density, log_raw, film.log_exposure)
        stages['film_density'] = density
        return film, curves, density

    def stock(self, name):
        s = self.data.stock(name)
        if self.uniform_grid:
            s.log_exposure = numpy.linspace(-3.0, 4.0, len(s.log_exposure))
        return s

    def print_scan(self, o, film, curves, density, y_shift, m_shift,
                   preflash_on, stages):
        d = self.data
        if o.paper is None:
            scanned = film
            dens = density
        else:
            paper = self.stock(o.paper)
            c, m, y = d.neutral_filters(o.paper, o.film)
            filters = (c, m + m_shift, y + y_shift)
            illum = d.enlarger_illuminant(*filters)
            sens = paper.sensitivity
            factor = self.print_exposure_factor(film, curves, illum, sens,
                                                o.ev, o.paper, filters)
            stages['print_exposure_factor'] = factor
            preflash = numpy.zeros(3)
            if preflash_on and o.preflash_exposure > 0:
                pf_filters = (c, m + o.preflash_m_shift,
                              y + o.preflash_y_shift)
                pf = d.enlarger_illuminant(*pf_filters)
                if self.approx is None:
                    t = numpy.nan_to_num(10.0 ** (-film.base_density) * pf,
                                         nan=0.0)
                    preflash = t @ sens
                else:
                    # the print at zero film density
                    preflash = self.spectral_sum(
                        numpy.zeros((1, 3)), film.channel_density,
                        film.base_density, pf, sens,
                        ('print', o.film, o.paper), pf_filters)[0]
                preflash = preflash * o.preflash_exposure
            praw = self.spectral_sum(density, film.channel_density,
                                     film.base_density, illum, sens,
                                     ('print', o.film, o.paper), filters)
            v = praw * factor + preflash
            lr = numpy.log10(numpy.maximum(v, 0) + 1e-10)
            v = 10.0 ** lr * o.print_exposure
            lr = numpy.log10(numpy.maximum(v, 0) + 1e-10)
            stages['print_log_raw'] = lr
            pcurves = eval_curves(paper, o.print_gamma)
            dens = interp_curves(lr, paper.log_exposure, pcurves)
            stages['print_density'] = dens
            scanned = paper

        illum, norm, m_out = d.scan_setup(scanned)
        xyz = self.spectral_sum(dens, scanned.channel_density,
                                scanned.base_density, illum, d.cmf,
                                ('scan', scanned.name)) / norm
        xyz = 10.0 ** numpy.log10(numpy.maximum(xyz, 0) + 1e-10)
        return xyz @ m_out.T

    def auto_shifts(self, o):
        """(y, m) print filter shifts that print a mid-grey neutral, solved
        with preflash off and starting from 0, as the ART driver does, with
        the damped Newton of negs (print_balance.rs: solve_2x2)"""
        film, curves, density = self.film_stage(
            o, numpy.full((1, 3), 0.184 * 2.0 ** o.ev), {})

        def f(x):
            m, y = x
            r, g, b = self.print_scan(o, film, curves, density, y, m,
                                      False, {})[0]
            gd = max(g, 1e-6)
            return numpy.array([(r - g) / gd, (b - g) / gd])

        x = solve_2x2(f, numpy.zeros(2), lim=AUTO_SHIFT_MAX)
        r = f(x)
        if not float(r @ r) <= AUTO_SHIFT_TOL:
            # mid-grey can't be made neutral: no shift
            return 0.0, 0.0
        m, y = x
        return y, m

    def simulate(self, rgb, opts=None, stages=None):
        """rgb: (N, 3) linear BT.2020. Returns the output (N, 3) linear
        BT.2020; if stages is a dict, the intermediate results are stored
        there"""
        o = Options(opts)
        if stages is None:
            stages = {}
        rgb = numpy.asarray(rgb, dtype=numpy.float64)
        rgb = rgb * 2.0 ** (o.input_gain + o.ev)
        film, curves, density = self.film_stage(o, rgb, stages)
        y_shift, m_shift = o.y_shift, o.m_shift
        if o.auto_ym_shifts and o.paper is not None:
            ay, am = self.auto_shifts(o)
            stages['auto_shifts'] = (ay, am)
            y_shift += ay
            m_shift += am
        out = self.print_scan(o, film, curves, density, y_shift, m_shift,
                              True, stages)
        if o.output_black_offset:
            out = out + o.output_black_offset * 2000.0 / 65535.0
        stages['out'] = out
        return out


# bound of the auto print filter shifts, and maximum squared residual of a
# successful solve
AUTO_SHIFT_MAX = 150.0
AUTO_SHIFT_TOL = 1e-6


def masked_light(cd, base, illum, m):
    """the light through the base, (W, K), and the dye densities, with the
    wavelengths without data zeroed"""
    bad = ~(numpy.isfinite(cd).all(axis=1) & numpy.isfinite(base)
            & numpy.isfinite(illum))
    t = numpy.where(bad, 0.0, 10.0 ** (-numpy.where(bad, 0.0, base))
                    * numpy.where(bad, 0.0, illum))
    return t[:, None] * numpy.nan_to_num(m), numpy.where(bad[:, None], 0.0, cd)


def segment(x, u, n):
    """split the W points x (W, D), with importance u (W,), into n contiguous
    groups minimizing the total importance-weighted squared spread (dynamic
    programming). Returns the start of each group, followed by W"""
    W = len(x)
    S0 = numpy.concatenate([[0], numpy.cumsum(u)])
    S1 = numpy.vstack([numpy.zeros(x.shape[1]),
                       numpy.cumsum(u[:, None] * x, axis=0)])
    S2 = numpy.concatenate([[0], numpy.cumsum(u * (x * x).sum(axis=1))])

    def cost(a, b):
        s0 = S0[b] - S0[a]
        if s0 <= 0:
            return 0.0
        s1 = S1[b] - S1[a]
        return max(S2[b] - S2[a] - (s1 @ s1) / s0, 0.0)

    n = min(n, W)
    best = numpy.full((n + 1, W + 1), numpy.inf)
    arg = numpy.zeros((n + 1, W + 1), dtype=int)
    best[0, 0] = 0
    for k in range(1, n + 1):
        for b in range(k, W + 1):
            for a in range(k - 1, b):
                v = best[k - 1, a] + cost(a, b)
                if v < best[k, b]:
                    best[k, b] = v
                    arg[k, b] = a
    res = [W]
    b = W
    for k in range(n, 0, -1):
        b = arg[k, b]
        res.append(b)
    return res[::-1]


def initial_nodes(cd, light, hi, n):
    """starting nodes for the fit: the light-weighted average densities of n
    groups of wavelengths with similar densities"""
    u = (light / numpy.maximum(light.sum(axis=0), 1e-30)).max(axis=1)
    groups = segment(cd * hi, u, n)
    w = light.sum(axis=1)
    X = []
    for a, b in zip(groups[:-1], groups[1:]):
        ws = w[a:b].sum()
        X.append(w[a:b] @ cd[a:b] / ws if ws > 0 else cd[a:b].mean(axis=0))
    return numpy.array(X)


def density_samples(lo, hi, n=1500, seed=0):
    """densities to fit the approximations on: random in the box, plus its
    diagonal and corners"""
    rng = numpy.random.default_rng(seed)
    d = lo + rng.random((n, 3)) * (hi - lo)
    t = numpy.linspace(0, 1, 101)[:, None]
    corners = numpy.array(numpy.meshgrid(*[[a, b] for a, b in zip(lo, hi)]))
    return numpy.vstack([d, lo + t * (hi - lo), corners.reshape(3, -1).T])


def fit_exponentials(cd, light, lo, hi, X0, iters=60):
    """nodes X (K, 3) and weights lam (K, C) such that
    sum_k 10^-(d . X_k) lam[k] ~= sum_w 10^-(d . cd_w) light[w] for the
    densities d in the box [lo, hi], in relative terms (Levenberg-Marquardt
    on the nodes, linear least squares for the weights)"""
    d = density_samples(lo, hi)
    Y = (10.0 ** (-(d @ cd.T))) @ light                   # (N, C)
    Wt = 1.0 / numpy.maximum(Y, 1e-30)
    ones = numpy.ones((Y.shape[1], len(d), 1))

    def solve(X):
        E = 10.0 ** (-(d @ X.T))                           # (N, K)
        A = E[None, :, :] * Wt.T[:, :, None]               # (C, N, K)
        q, r = numpy.linalg.qr(A)
        lam = numpy.linalg.solve(r, q.transpose(0, 2, 1) @ ones)[..., 0]
        res = (A @ lam[..., None])[..., 0] - 1
        return lam.T, res.ravel()

    X = numpy.array(X0, dtype=float)
    lam, r = solve(X)
    mu = 1e-3
    h = 1e-6
    for _ in range(iters):
        J = numpy.empty((len(r), X.size))
        for i in range(X.size):
            Xh = X.copy()
            Xh.flat[i] += h
            J[:, i] = (solve(Xh)[1] - r) / h
        g = J.T @ r
        H = J.T @ J
        improved = False
        while mu < 1e8:
            step = numpy.linalg.solve(H + mu * numpy.diag(numpy.diag(H) + 1e-12),
                                      -g)
            Xt = X + step.reshape(X.shape)
            lt, rt = solve(Xt)
            if rt @ rt < r @ r:
                X, lam, r = Xt, lt, rt
                mu = max(mu / 3, 1e-9)
                improved = True
                break
            mu *= 4
        if not improved:
            break
    return X, lam


def filter_terms(data):
    """the enlarger light is sum_s filter_coefficients(c, m, y)[s] *
    filter_terms[:, s]: term s (a bit mask of the C, M, Y filters) is the
    lamp times the dichroic transmittances of the filters in s"""
    lamp = data.illuminants[ENLARGER_ILLUMINANT]
    res = numpy.empty((len(lamp), 8))
    for s in range(8):
        t = lamp.copy()
        for f in range(3):
            if s & (1 << f):
                t = t * data.dichroics[:, f]
        res[:, s] = t
    return res


def filter_coefficients(c, m, y):
    """1 - (1 - D) (1 - t) = t + (1 - t) D for each filter, with
    t = 10^(-cc / 100): the coefficient of term s is the product of (1 - t)
    for the filters in s and t for the others"""
    t = 10.0 ** (-numpy.array([c, m, y]) / 100.0)
    res = numpy.empty(8)
    for s in range(8):
        v = 1.0
        for f in range(3):
            v *= (1 - t[f]) if s & (1 << f) else t[f]
        res[s] = v
    return res


class SpectralApprox:
    """the approximation of the spectral sums of the CTL: each sum over the
    81 wavelengths is replaced by n terms 10^-(d . X_k) lam_k, with nodes X
    and weights lam fitted offline over the density range of the stock.
    The print sums ('print', film, paper) have weights for each of the 8
    filter terms of the enlarger light, (n, 8, 3); the scan sums ('scan',
    stock) have weights (n, 3)"""

    def __init__(self, model, n):
        self.model = model
        self.n = n
        self.cache = {}

    def density_range(self, stock):
        curves = eval_curves(stock, 1.0)
        lo = numpy.nanmin(curves, axis=0)
        hi = numpy.nanmax(curves, axis=0)
        if stock.info.get('stage') == 'printing':
            return lo, hi
        # films are developed with normalized curves
        return numpy.zeros(3), hi - lo

    def get(self, key):
        if key not in self.cache:
            self.cache[key] = self.compute(key)
        return self.cache[key]

    def compute(self, key):
        m = self.model
        d = m.data
        if key[0] == 'print':
            film = m.stock(key[1])
            paper = m.stock(key[2])
            # starting nodes from the neutral light
            illum = d.enlarger_illuminant(*d.neutral_filters(key[2], key[1]))
            light, cd = masked_light(film.channel_density, film.base_density,
                                     illum, paper.sensitivity)
            lo, hi = self.density_range(film)
            X0 = initial_nodes(cd, light, hi, self.n)
            # the 24 sums: filter term s, paper channel c
            tl, _ = masked_light(film.channel_density, film.base_density,
                                 numpy.ones(len(cd)), paper.sensitivity)
            terms = filter_terms(d)
            light = (terms[:, :, None] * tl[:, None, :]).reshape(len(cd), -1)
            X, lam = fit_exponentials(cd, light, lo, hi, X0)
            return X, lam.reshape(len(X), 8, 3)
        stock = m.stock(key[1])
        illum, norm, _ = d.scan_setup(stock)
        light, cd = masked_light(stock.channel_density, stock.base_density,
                                 illum, d.cmf)
        lo, hi = self.density_range(stock)
        X0 = initial_nodes(cd, light, hi, self.n)
        return fit_exponentials(cd, light, lo, hi, X0)


def solve_2x2(f, x0, h=0.05, max_iter=50, lim=None):
    """print_balance.rs: solve_2x2; with lim, x is kept within +-lim"""
    def norm2(r):
        return float(r[0] * r[0] + r[1] * r[1])
    x = numpy.array(x0, dtype=float)
    r = f(x)
    lam = 1e-3
    for _ in range(max_iter):
        if norm2(r) < 1e-28:
            break
        jac = numpy.zeros((2, 2))
        for k in range(2):
            hi = x.copy()
            lo = x.copy()
            hi[k] += h
            lo[k] -= h
            jac[:, k] = (f(hi) - f(lo)) / (2 * h)
        a = jac.T @ jac
        g = jac.T @ r
        improved = False
        while lam < 1e12:
            m = a.copy()
            m[0, 0] *= 1 + lam
            m[1, 1] *= 1 + lam
            det = m[0, 0] * m[1, 1] - m[0, 1] * m[1, 0]
            if det == 0 or not math.isfinite(det):
                lam *= 10
                continue
            step = numpy.array([-(m[1, 1] * g[0] - m[0, 1] * g[1]) / det,
                                -(m[0, 0] * g[1] - m[1, 0] * g[0]) / det])
            trial = x + step
            if lim is not None:
                trial = numpy.clip(trial, -lim, lim)
                step = trial - x
            rt = f(trial)
            if norm2(rt) < norm2(r):
                tiny = numpy.max(numpy.abs(step)) < 1e-10
                x = trial
                r = rt
                lam = max(lam / 10, 1e-12)
                improved = not tiny
                break
            lam *= 10
        if not improved:
            break
    return x
