# spektrafilm.ctl: generator and tests

`spektrafilm.ctl` ports the per-pixel core of the
[spektrafilm](https://github.com/andreavolpato/spektrafilm) film simulation to
CTL, following its Rust port in [negs](https://github.com/noahhaasis/negs):

1. **Expose:** spectral upsampling of the linear Rec.2020 input, using a
   reflectance LUT (`athanor2026beta2`), to the film's raw exposure.
2. **Develop the film:** characteristic curves, plus the non-spatial part of
   the DIR couplers.
3. **Print:** a spectral enlarger with dichroic filters and neutral print
   filters, onto the paper's spectral sensitivity, with print exposure
   compensation and preflash.
4. **Develop the print.**
5. **Scan:** under the paper's viewing illuminant, then CAT02 to Rec.2020.
6. **Optional auto Y/M shifts:** neutralize mid-grey.
7. **Output gamut compression** (`oklch`, negs' default): the output is
   compressed into the gamut of a target colourspace (sRGB by default;
   Display P3, Rec.2020 or off) instead of being clipped by the conversion
   to the output profile. In OkLCh, a lightness knee rolls back values above
   white, then the chroma is rolled off smoothly toward the maximum the
   target holds at the same lightness and hue; colours below 95% of that
   maximum are left alone. Prints often fall outside sRGB (with a negative
   channel, for saturated colours), so the clipping alone would shift those
   colours by up to about ΔE00 10. The target should be the gamut of the
   export: compressing to sRGB and exporting to a wider colourspace
   desaturates colours the export could hold.

The script does not simulate grain, halation, diffusion, blur, the spatial
diffusion of the DIR couplers or glare.

## Stocks

By default the generator includes 28 films and 9 papers or print films: the
20 colour films and 7 colour papers of the ART driver
(`tools/extlut/spektrafilm_mklut.py`), plus all the black and white stocks
of negs (which the Negs app lists by default):

- **Black and white films:** Fujifilm Neopan 100 Acros II, Ilford Delta
  3200, FP4 Plus and HP5 Plus, Kodak Double-X 5222, T-MAX 100, Tri-X 400
  (experimental) and Tri-X Reversal 7266.
- **Black and white print materials:** Ilford Multigrade RC Deluxe Grade 2
  (experimental) and Kodak Print Film 2302.

As in negs, a black and white stock has a single channel, which the
pipeline replicates on its three channels (`profile.rs:
resolve_for_render`): the dye density counts once in every spectral sum,
and the DIR couplers reduce to self-inhibition. Its profile holds curves for
several development times; the script uses the profile's default one (negs'
default too). Black and white films can be printed on colour papers and
colour films on black and white papers. On a black and white paper the auto
Y/M shifts are skipped: the filters change the exposure, not the colour.
Only Tri-X 400 has neutral print filters for the colour papers; the other
black and white films get negs' fallback (C0 M50 Y50), which prints them
with a strong colour cast, as in negs: use the auto Y/M shifts for a neutral
print.

The black and white stocks come after the colour ones in the combo boxes, so
the film indices saved in existing sidecars keep their meaning. The paper
"None" moves after the new papers.

The gamma morph of negs scales the fast, mid and slow components of a curve
model (positions 0, n/2 and n-1 by center). Most models have 3 components,
all scaled; some black and white films have 4, and the second fastest keeps
its shape. The script does the same.

## Approximations

ART bakes the script into a 3D LUT (36³ by default) every time a parameter
changes, so the script trades a little accuracy for speed:

- **Spectral sums.** The print (film density to paper exposure) and the scan
  (density to XYZ) are sums over 81 wavelengths of 10^-(d · cd(λ)) times a
  light. Each is replaced by `--terms` (default 12) exponential terms
  10^-(d · X_k) λ_k, with nodes X and weights λ fitted by the generator over
  the density range of the stock: Levenberg-Marquardt on the nodes, starting
  from groups of wavelengths with similar dye densities, and linear least
  squares for the weights, minimizing the relative error.
  - The scan light (the viewing illuminant) is fixed, so each stock has one
    set of weights.
  - The print light depends on the C, M, Y filters, but each dichroic filter
    transmits t + (1 - t) D(λ), with t = 10^(-cc / 100): the filtered lamp is
    exactly a combination of 8 fixed spectra, with coefficients that depend
    only on the filter values. Each film and paper pair has weights for each
    of the 8 spectra, which the script combines once per call. So the
    approximation holds for any filter, exposure or gamma setting. The
    preflash is the print sum at zero film density.
- **tc tables.** The film raw exposure as a function of the tc chromaticity
  is a 96² table per film (negs uses a 192² table with Mitchell bicubic
  filtering), interpolated with Catmull-Rom bicubic filtering.

Compared with the exact pipeline (the numpy model, which matches negs), the
differences are well below the error of the 3D LUT ART bakes the exact
pipeline into, which is about ΔE00 0.2 on average, with a 99th percentile of
about 3. Over all the films and papers, with four parameter sets, on a 17³
lattice of the LUT, the difference is ΔE00 0.014 on average, with a 99th
percentile of 0.1 and a maximum of 1.1 (the `approx` test). The smaller tc
table gives most of the maximum; the spectral sums alone (12 terms) give
0.01 on average and at most 0.2. A 36³ bake takes about 0.17 s (0.4 s with
the exact sums), 0.23 s with the auto Y/M shifts and 0.22 s with film or
print gamma ≠ 1. The gamut compression adds about 10% to the bake time.
Loading the script, once per ART session, takes about 0.6 s.

## Files

- `spektrafilm_model.py`: loads the data and holds a numpy reference model
  of the pipeline. The model matches the negs CPU pipeline to about 1e-7.
- `spektrafilm_template.ctl`: the CTL code. The generator fills in its
  `@@...@@` placeholders.
- `spektrafilm_mkctl.py`: the generator. It writes `data/luts/spektrafilm.ctl`
  (the code and the parameters) and `data/luts/_spektrafilm_data.ctl` (the
  data tables, about 11 MB), which the script imports. ART adds the
  script's folder to the module search path, and does not list
  `_spektrafilm_data.ctl` as a LUT because it has no `@ART-label`.
- `spektrafilm_test.py`: the checks (see below).
- `spektrafilm_extract_constants.py`: extracts from the negs sources the
  constants compiled into the negs binaries (CMFs, illuminants, CAT
  matrices, colourspaces, the OkLab matrices and the settings of the output
  gamut compression). It writes `spektrafilm_constants.json`.

## Requirements

- A negs installation. By default the tools use the app bundle,
  `/Applications/Negs.app`: the command line in `Contents/MacOS` and the data
  in `Contents/Resources/data`. Use `--negs-bin` and `--negs-data` to
  point elsewhere.
- Python 3.11 or later, with numpy and tifffile.
- For the `ctl` test: `ctlrender` and the OpenEXR Python module.

The per-film tc tables (film raw exposure as a function of chromaticity) are
extracted by running the negs command line with `SPEKTRAFILM_DUMP_TC_LUT`.
Pass `--cache-dir` to keep them between runs. The maximum-chroma tables of
the gamut compression are computed by the generator, by bisection as negs
does (64 lightness × 720 hue values for each target).

## Regenerating

    python3 tools/spektrafilm_ctl/spektrafilm_mkctl.py --cache-dir /tmp/tccache

Fitting the print sums of all the film and paper pairs takes about 35
minutes.

Options:
- `--films` and `--papers` select the stocks, as comma-separated profile
  names.
- `--tc-size` sets the resolution of the tc tables. The default, 96, gives a
  data file of about 11 MB; 128 lowers the error of the tc lookup a little
  (ΔE00 0.004 instead of 0.007 on average, at most 1.0 instead of 1.15) for
  a data file of about 17 MB.
- `--terms` sets the number of terms of the approximated spectral sums
  (default 12).
- `--lut-size` sets the `@ART-lut` dimension. The default, 36, takes about
  0.17 s to bake; 64 takes about 0.9 s.

## Tests

    python3 tools/spektrafilm_ctl/spektrafilm_test.py negs --cache-dir /tmp/tccache
    python3 tools/spektrafilm_ctl/spektrafilm_test.py ctl --cache-dir /tmp/tccache
    python3 tools/spektrafilm_ctl/spektrafilm_test.py approx --cache-dir /tmp/tccache

- `negs` compares the numpy model with the negs command line, stage by
  stage, on a set of test colours, films, papers and parameters. Expected:
  output errors of about 1e-7.
- `ctl` generates the script (about 35 minutes, for the fits), runs it with
  `ctlrender` and compares it with the model with the same tables and
  approximations. Expected: relative errors of about 1e-4 or less, at
  float32 precision (the tolerance is 2e-4: the sums of weighted terms of
  mixed sign lose a little precision in float32). It also reports the
  difference from exact negs, as ΔE00: about 0.01 on average.
- `approx` measures the visual difference (ΔE00) between the approximated and
  the exact model, for all the films and papers with four parameter sets, on
  a 17³ lattice of the LUT (about 40 minutes).
