#!/usr/bin/env python3
#
# Checks for spektrafilm.ctl and its numpy reference model:
#
#  negs     compare the numpy model (spektrafilm_model.py) with the negs
#           command line, stage by stage, on a test image, for a set of
#           films, papers and options
#  ctl      compare a generated spektrafilm.ctl (run with ctlrender) with
#           the numpy model of the same tables
#
# usage: spektrafilm_test.py negs|ctl [options]

import argparse
import itertools
import json
import os
import subprocess
import sys
import tempfile

import numpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spektrafilm_model as sm  # noqa: E402


def test_colors(seed=0):
    """greys, primaries, random colours, very bright and out-of-gamut
    values, near-black: (N, 3) linear BT.2020"""
    rng = numpy.random.default_rng(seed)
    greys = numpy.geomspace(1e-4, 16, 40)
    res = [numpy.stack([greys] * 3, axis=1)]
    prim = []
    for lvl in [0.02, 0.18, 0.7, 3.0]:
        for c in itertools.product([0, 0.05, 1], repeat=3):
            if any(c):
                prim.append(numpy.array(c) * lvl)
    res.append(numpy.array(prim))
    res.append(rng.uniform(0, 1, (300, 3)) ** 2.2)
    res.append(rng.uniform(0, 8, (60, 3)))
    res.append(rng.uniform(-0.05, 0.5, (60, 3)))  # some negative components
    res.append(rng.uniform(0, 0.002, (20, 3)))
    rgb = numpy.concatenate(res)
    return rgb


DUMPS = {
    'film_raw': 'SPEKTRAFILM_DUMP_FILM_RAW',
    'film_log_raw': 'SPEKTRAFILM_DUMP_FILM_LOG_RAW',
    'film_density': 'SPEKTRAFILM_DUMP_FILM_DENSITY',
    'print_density': 'SPEKTRAFILM_DUMP_PRINT_DENSITY',
}


def run_negs(data, rgb, opts, tmp):
    import tifffile
    o = sm.Options(opts)
    n = len(rgb)
    w = 32
    h = (n + w - 1) // w
    img = numpy.zeros((h * w, 3), dtype=numpy.float32)
    img[:n] = rgb
    inp = os.path.join(tmp, 'in.tif')
    tifffile.imwrite(inp, img.reshape(h, w, 3))
    params = os.path.join(tmp, 'params.json')
    with open(params, 'w') as f:
        json.dump(data.negs_params(opts), f)
    env = dict(os.environ)
    env['SPEKTRAFILM_BACKEND'] = 'cpu'
    for k, v in DUMPS.items():
        env[v] = os.path.join(tmp, k + '.bin')
        if os.path.exists(env[v]):
            os.unlink(env[v])
    raw = os.path.join(tmp, 'out.raw')
    cmd = [data.negs_bin, 'process', inp, '-o', os.path.join(tmp, 'out.tif'),
           '--film', o.film, '--params', params, '--raw-out', raw,
           '--data-dir', data.data_dir]
    if o.paper is None:
        cmd.append('--scan-film')
    else:
        cmd += ['--paper', o.paper]
    res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True)
    if res.returncode != 0:
        raise RuntimeError(res.stdout)
    out = {}
    for k in list(DUMPS) + ['out']:
        p = raw if k == 'out' else os.path.join(tmp, k + '.bin')
        if os.path.exists(p):
            out[k] = numpy.fromfile(p, dtype=numpy.float64).reshape(-1, 3)[:n]
    if o.output_gamut and 'out' in out:
        # negs writes the output colourspace the compression targets
        g = data.gamut_compressor(o.output_gamut)
        out['out'] = out['out'] @ g.to_bt2020.T
    return out


def compare(name, ref, got):
    err = numpy.abs(ref - got)
    worst = numpy.unravel_index(numpy.argmax(err), err.shape)
    return err.max(), worst


CASES = [
    {},
    {'film': 'kodak_portra_400', 'paper': 'kodak_portra_endura', 'ev': 1.3},
    {'film': 'kodak_ektar_100', 'paper': 'fujifilm_crystal_archive_typeii',
     'y_shift': 4, 'm_shift': -3, 'print_exposure': 1.4},
    {'film': 'kodak_vision3_500t', 'paper': 'kodak_2383'},
    {'film': 'kodak_vision3_250d', 'paper': 'kodak_2393', 'dir_amount': 1.7},
    {'film': 'fujifilm_velvia_100', 'paper': None},
    {'film': 'kodak_ektachrome_100', 'paper': 'kodak_endura_premier'},
    {'film': 'kodak_gold_200', 'paper': None},
    {'film': 'fujifilm_pro_400h', 'paper': 'kodak_supra_endura',
     'film_gamma': 0.8, 'print_gamma': 1.2, 'dir_amount': 0},
    {'film': 'kodak_portra_160', 'paper': 'kodak_ektacolor_edge',
     'preflash_exposure': 0.05, 'preflash_y_shift': 5, 'ev': -1},
    {'film': 'kodak_ektar_100', 'paper': 'kodak_ektacolor_edge',
     'output_gamut': 'sRGB'},
    {'film': 'kodak_vision3_250d', 'paper': 'kodak_2383', 'ev': 1,
     'output_gamut': 'Display P3'},
    {'film': 'fujifilm_velvia_100', 'paper': None,
     'output_gamut': 'ITU-R BT.2020'},
    # black and white
    {'film': 'ilford_hp5_plus', 'paper': 'ilford_mgrc_deluxe_grade2'},
    {'film': 'kodak_trix', 'paper': None},
    {'film': 'kodak_doublex', 'paper': 'kodak_2302', 'dir_amount': 1.5},
    {'film': 'kodak_tmax_100', 'paper': 'ilford_mgrc_deluxe_grade2',
     'film_gamma': 1.2, 'print_gamma': 0.9},
    {'film': 'kodak_trix400_d76_8min', 'paper': 'kodak_endura_premier'},
    {'film': 'kodak_portra_400', 'paper': 'ilford_mgrc_deluxe_grade2'},
    {'film': 'ilford_delta_3200', 'paper': None, 'ev': 1},
    {'film': 'fujifilm_acros_100_ii', 'paper': 'kodak_2302',
     'output_gamut': 'sRGB', 'preflash_exposure': 0.03},
    {'film': 'ilford_fp4_plus', 'paper': 'fujifilm_crystal_archive_typeii'},
]


def cmd_negs(args):
    data = sm.NegsData(args.negs_data, args.negs_bin, args.method,
                       args.cache_dir)
    model = sm.Model(data)
    rgb = test_colors()
    worst_out = 0
    with tempfile.TemporaryDirectory() as tmp:
        for case in CASES:
            ref = run_negs(data, rgb, case, tmp)
            stages = {}
            model.simulate(rgb, case, stages)
            line = []
            for k in list(DUMPS) + ['out']:
                if k in ref and k in stages:
                    e, (i, c) = compare(k, ref[k], stages[k])
                    line.append(f'{k}={e:.2e}')
                    if k == 'out':
                        worst_out = max(worst_out, e)
                        if e > args.tol:
                            line.append(f'[px {i} {rgb[i]} ch {c}: '
                                        f'{ref[k][i]} vs {stages[k][i]}]')
            print(json.dumps(case), ' '.join(line))
    print(f'max output error: {worst_out:.3e}')
    return 0 if worst_out <= args.tol else 1


CTL_WRAPPER = """

void main(input varying float rIn, input varying float gIn,
          input varying float bIn, input varying float aIn,
          output varying float rOut, output varying float gOut,
          output varying float bOut, output varying float aOut,
          input uniform float film = 0, input uniform float paper = 0,
          input uniform float input_gain = 0,
          input uniform float output_black_offset = 0,
          input uniform float output_gamut = 0,
          input uniform float camera_expcomp = 0,
          input uniform float print_exposure = 1,
          input uniform float auto_ym_shifts = 0,
          input uniform float y_shift = 0,
          input uniform float m_shift = 0,
          input uniform float dir_couplers_amount = 1,
          input uniform float film_gamma = 1,
          input uniform float print_gamma = 1,
          input uniform float preflash_exposure = 0,
          input uniform float preflash_y_shift = 0,
          input uniform float preflash_m_shift = 0)
{
    int f = film;
    int p = paper;
    int g = output_gamut;
    ART_main(rIn, gIn, bIn, rOut, gOut, bOut, f, p, input_gain,
             output_black_offset, g, camera_expcomp, print_exposure,
             auto_ym_shifts != 0, y_shift, m_shift, dir_couplers_amount,
             film_gamma, print_gamma, preflash_exposure, preflash_y_shift,
             preflash_m_shift);
    aOut = aIn;
}
"""

CTL_PARAMS = {
    'input_gain': 'input_gain',
    'ev': 'camera_expcomp',
    'print_exposure': 'print_exposure',
    'y_shift': 'y_shift',
    'm_shift': 'm_shift',
    'dir_amount': 'dir_couplers_amount',
    'film_gamma': 'film_gamma',
    'print_gamma': 'print_gamma',
    'preflash_exposure': 'preflash_exposure',
    'preflash_y_shift': 'preflash_y_shift',
    'preflash_m_shift': 'preflash_m_shift',
    'output_black_offset': 'output_black_offset',
}


def write_exr(path, rgb):
    import OpenEXR
    import Imath
    n = len(rgb)
    hdr = OpenEXR.Header(n, 1)
    hdr['channels'] = {c: Imath.Channel(Imath.PixelType(Imath.PixelType.FLOAT))
                       for c in 'RGBA'}
    f = OpenEXR.OutputFile(path, hdr)
    a = numpy.asarray(rgb, dtype=numpy.float32)
    f.writePixels({'R': a[:, 0].tobytes(), 'G': a[:, 1].tobytes(),
                   'B': a[:, 2].tobytes(),
                   'A': numpy.ones(n, numpy.float32).tobytes()})
    f.close()


def read_exr(path):
    import OpenEXR
    f = OpenEXR.InputFile(path)
    return numpy.stack([numpy.frombuffer(f.channel(c), dtype=numpy.float32)
                        for c in 'RGB'], axis=1).astype(numpy.float64)


def run_ctl(script, rgb, opts, films, papers, tmp):
    o = sm.Options(opts)
    inp = os.path.join(tmp, 'in.exr')
    out = os.path.join(tmp, 'out.exr')
    write_exr(inp, rgb)
    cmd = ['ctlrender', '-force', '-ctl', script]
    vals = {'film': films.index(o.film),
            'paper': len(papers) if o.paper is None else papers.index(o.paper),
            'auto_ym_shifts': 1 if o.auto_ym_shifts else 0,
            # combo index: 0 is off
            'output_gamut': (0 if o.output_gamut is None else
                             1 + sm.GAMUT_TARGETS.index(o.output_gamut))}
    for k, v in CTL_PARAMS.items():
        vals[v] = getattr(o, k)
    for k, v in vals.items():
        cmd += ['-param1', k, str(float(v))]
    cmd += [inp, out]
    # the data module is next to the script
    env = dict(os.environ, CTL_MODULE_PATH=os.path.dirname(script))
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True, env=env)
    if res.returncode != 0 or not os.path.exists(out):
        raise RuntimeError(res.stdout)
    return read_exr(out)


CTL_CASES = CASES + [
    {'film': 'kodak_portra_400', 'paper': 'kodak_portra_endura',
     'auto_ym_shifts': True, 'y_shift': 1.5},
    {'film': 'kodak_vision3_500t', 'paper': 'kodak_2383',
     'auto_ym_shifts': True},
    {'film': 'kodak_ektachrome_100', 'paper': 'kodak_endura_premier',
     'auto_ym_shifts': True},
    # the solver can't neutralize this: no auto shift
    {'film': 'kodak_ektachrome_100',
     'paper': 'fujifilm_crystal_archive_typeii', 'print_gamma': 1.4,
     'auto_ym_shifts': True},
    {'film': 'kodak_kodachrome_64', 'paper': None, 'film_gamma': 1.3,
     'dir_amount': 0.5},
    {'film': 'kodak_portra_800_push2', 'paper': 'kodak_endura_premier',
     'input_gain': 0.7, 'output_black_offset': 0.2},
    {'film': 'kodak_portra_400', 'paper': 'kodak_portra_endura',
     'auto_ym_shifts': True, 'output_gamut': 'sRGB',
     'output_black_offset': 0.1},
    {'film': 'ilford_hp5_plus', 'paper': 'kodak_portra_endura',
     'auto_ym_shifts': True},
    {'film': 'kodak_gold_200', 'paper': 'ilford_mgrc_deluxe_grade2',
     'auto_ym_shifts': True, 'print_exposure': 1.3},
]


def lab(rgb, data):
    """linear Rec.2020 -> CIELAB (D65 white, Y = 1)"""
    m = numpy.array(data.bt2020['rgb_to_xyz'])
    t = (numpy.maximum(rgb, 0) @ m.T) / numpy.array(
        data.bt2020['whitepoint_xyz'])
    d = 6 / 29
    f = numpy.where(t > d ** 3, numpy.cbrt(t), t / (3 * d * d) + 4 / 29)
    return numpy.stack([116 * f[:, 1] - 16, 500 * (f[:, 0] - f[:, 1]),
                        200 * (f[:, 1] - f[:, 2])], 1)


def de2000(lab1, lab2):
    """CIEDE2000 colour difference"""
    rad = numpy.radians
    L1, a1, b1 = lab1.T
    L2, a2, b2 = lab2.T
    Cm = (numpy.hypot(a1, b1) + numpy.hypot(a2, b2)) / 2
    G = 0.5 * (1 - numpy.sqrt(Cm ** 7 / (Cm ** 7 + 25.0 ** 7)))
    a1p, a2p = (1 + G) * a1, (1 + G) * a2
    C1p, C2p = numpy.hypot(a1p, b1), numpy.hypot(a2p, b2)
    h1p = numpy.degrees(numpy.arctan2(b1, a1p)) % 360
    h2p = numpy.degrees(numpy.arctan2(b2, a2p)) % 360
    zero = C1p * C2p == 0
    dh = h2p - h1p
    dh = numpy.where(dh > 180, dh - 360, numpy.where(dh < -180, dh + 360, dh))
    dh = numpy.where(zero, 0, dh)
    dHp = 2 * numpy.sqrt(C1p * C2p) * numpy.sin(rad(dh / 2))
    Lpm = (L1 + L2) / 2
    Cpm = (C1p + C2p) / 2
    hs = h1p + h2p
    hpm = numpy.where(zero, hs,
                      numpy.where(numpy.abs(h1p - h2p) <= 180, hs / 2,
                                  numpy.where(hs < 360, (hs + 360) / 2,
                                              (hs - 360) / 2)))
    T = (1 - 0.17 * numpy.cos(rad(hpm - 30)) + 0.24 * numpy.cos(rad(2 * hpm))
         + 0.32 * numpy.cos(rad(3 * hpm + 6))
         - 0.20 * numpy.cos(rad(4 * hpm - 63)))
    Rc = 2 * numpy.sqrt(Cpm ** 7 / (Cpm ** 7 + 25.0 ** 7))
    Sl = 1 + 0.015 * (Lpm - 50) ** 2 / numpy.sqrt(20 + (Lpm - 50) ** 2)
    Sc = 1 + 0.045 * Cpm
    Sh = 1 + 0.015 * Cpm * T
    Rt = -numpy.sin(rad(60 * numpy.exp(-(((hpm - 275) / 25) ** 2)))) * Rc
    dL = (L2 - L1) / Sl
    dC = (C2p - C1p) / Sc
    dH = dHp / Sh
    return numpy.sqrt(dL ** 2 + dC ** 2 + dH ** 2 + Rt * dC * dH)


def pq_lattice(n):
    """the lattice of the 3D LUTs ART bakes CTL scripts into (PQ shaper with
    scale 100)"""
    m1, m2 = 2610 / 16384, 2523 / 4096 * 128
    c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    p = numpy.linspace(0, 1, n) ** (1 / m2)
    g = 100 * (numpy.maximum(p - c1, 0) / (c2 - c3 * p)) ** (1 / m1)
    R, G, B = numpy.meshgrid(g, g, g, indexing='ij')
    return numpy.stack([R.ravel(), G.ravel(), B.ravel()], 1)


def approx_model(data, approx, tc_size):
    """the model with the approximations of the CTL: the spectral sums of
    approx, and Catmull-Rom lookups in the tc tables of the given size"""
    import spektrafilm_mkctl as mk
    tables = {}

    def lookup(film, tx, ty):
        if film not in tables:
            tables[film] = mk.tc_table(data, film, tc_size)
        n = tc_size - 1
        return sm.bicubic_catmull_rom(tables[film], tx * n, ty * n)
    model = sm.Model(data)
    model.tc_lookup = lookup
    model.uniform_grid = True
    model.approx = approx
    return model


APPROX_SETTINGS = [{}, {'ev': 2}, {'ev': -2, 'print_gamma': 1.3},
                   {'y_shift': 8, 'm_shift': -8, 'film_gamma': 0.8}]


def cmd_approx(args):
    """visual difference (CIEDE2000) between the approximated model of the
    CTL and the exact one, for all the films and papers of the generator"""
    import spektrafilm_mkctl as mk
    data = sm.NegsData(args.negs_data, args.negs_bin, args.method,
                       args.cache_dir)
    exact = sm.Model(data)
    approx = approx_model(data, sm.SpectralApprox(sm.Model(data), args.terms),
                          args.tc_size)
    rgb = pq_lattice(17)
    allde = []
    for f in mk.FILMS:
        for p in mk.PAPERS + [None]:
            for e in APPROX_SETTINGS:
                o = dict(film=f, paper=p, **e)
                de = de2000(lab(exact.simulate(rgb, o), data),
                            lab(approx.simulate(rgb, o), data))
                allde.append(de)
        de = numpy.concatenate(allde)
        print(f'{f}: dE00 so far: mean {de.mean():.3f} '
              f'p99 {numpy.percentile(de, 99):.3f} max {de.max():.3f}',
              flush=True)
    return 0


def cmd_ctl(args):
    import spektrafilm_mkctl as mk
    data = sm.NegsData(args.negs_data, args.negs_bin, args.method,
                       args.cache_dir)
    rgb = test_colors()
    with tempfile.TemporaryDirectory() as tmp:
        gen = argparse.Namespace(
            output=os.path.join(tmp, 'spektrafilm.ctl'),
            negs_bin=args.negs_bin, negs_data=args.negs_data,
            method=args.method, films=None, papers=None,
            tc_size=args.tc_size, terms=args.terms, lut_size=36,
            cache_dir=args.cache_dir)
        films, papers, approx = mk.generate(gen)
        script = os.path.join(tmp, 'test.ctl')
        with open(gen.output) as f:
            src = f.read()
        with open(script, 'w') as f:
            f.write(src + CTL_WRAPPER)
        # the model with the same tables and approximations as the CTL
        model = approx_model(data, approx, args.tc_size)
        exact = sm.Model(data)
        worst = 0
        for case in CTL_CASES:
            got = run_ctl(script, rgb, case, films, papers, tmp)
            ref = model.simulate(rgb, case)
            ex = exact.simulate(rgb, case)
            err = numpy.abs(got - ref) / numpy.maximum(numpy.abs(ref), 0.01)
            de = de2000(lab(ex, data), lab(got, data))
            i = numpy.unravel_index(numpy.argmax(err), err.shape)[0]
            worst = max(worst, err.max())
            print(json.dumps(case), f'ctl/model rel={err.max():.2e} '
                  f'ctl/negs dE00 mean={de.mean():.3f} max={de.max():.3f}',
                  f'[px {i} {rgb[i]}: {got[i]} vs {ref[i]}]'
                  if err.max() > args.tol else '')
    print(f'max ctl/model error: {worst:.3e}')
    return 0 if worst <= args.tol else 1


def getopts():
    p = argparse.ArgumentParser()
    p.add_argument('command', choices=['negs', 'ctl', 'approx'])
    p.add_argument('--negs-bin', default=sm.DEFAULT_NEGS_BIN)
    p.add_argument('--negs-data', default=sm.DEFAULT_NEGS_DATA)
    p.add_argument('--method', default=sm.DEFAULT_METHOD)
    p.add_argument('--cache-dir')
    p.add_argument('--tol', type=float, default=2e-4)
    p.add_argument('--tc-size', type=int, default=96)
    p.add_argument('--terms', type=int, default=12)
    return p.parse_args()


def main():
    args = getopts()
    if args.command == 'negs':
        sys.exit(cmd_negs(args))
    if args.command == 'approx':
        sys.exit(cmd_approx(args))
    sys.exit(cmd_ctl(args))


if __name__ == '__main__':
    main()
