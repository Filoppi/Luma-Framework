"""Print Oklab::Gamut initializers for Oklab.hlsl. Requires NumPy.

    python generate_oklab_gamut.py
    python generate_oklab_gamut.py --polynomial-only
    python generate_oklab_gamut.py --name display_p3 --primaries .68 .32 .265 .69 .15 .06
    python generate_oklab_gamut.py --name ap1 --primaries .713 .293 .165 .830 .128 .044 --white .32168 .33767
    python generate_oklab_gamut.py --primaries .708 .292 .17 .797 .131 .046 --cusp-samples 4096 > bt2020.csv

See https://bottosson.github.io/posts/gamutclipping/ and its fitting notebook.
We start from the roots of the channel cubics instead of a previous fit.
For gamuts without three ordered hue sectors, --cusp-samples gives the
boundary connected to neutral without assuming which RGB channel limits it.
"""
import argparse
import sys

import numpy as np


D65 = (.3127, .3290)
BT709 = (.64, .33, .30, .60, .15, .06)
BT2020 = (.708, .292, .170, .797, .131, .046)

# Match Oklab.hlsl, including its choice of D65.
RGB709_TO_LMS = np.array([
    [.4122214708, .5363325363, .0514459929],
    [.2119034982, .6806995451, .1073969566],
    [.0883024619, .2817188376, .6299787005],
])
LMS_ROOT_TO_LAB = np.array([
    [.2104542553, .7936177850, -.0040720468],
    [1.9779984951, -2.4285922050, .4505937099],
    [.0259040371, .7827717662, -.8086757660],
])
AB_TO_LMS_ROOT = np.array([
    [.3963377774, .2158037573],
    [-.1055613458, -.0638541728],
    [-.0894841775, -1.2914855480],
])


def rgb_to_xyz(primaries, white):
    xy = np.reshape(primaries, (3, 2))
    basis = np.column_stack((xy, 1 - xy.sum(axis=1))).T

    def xyz(x, y):
        return np.array([x, y, 1 - x - y]) / y

    if white[1] <= 0 or not np.isfinite([*primaries, *white]).all():
        raise ValueError("Expected finite xy coordinates and positive white y")
    source = xyz(*white)
    weights = np.linalg.solve(basis, source)
    if np.any(weights <= 0):
        raise ValueError("White must lie inside the primary triangle")
    matrix = basis * weights
    if tuple(white) != D65:
        bradford = np.array([[.8951, .2664, -.1614], [-.7502, 1.7135, .0367], [.0389, -.0685, 1.0296]])
        scale = (bradford @ xyz(*D65)) / (bradford @ source)
        matrix = np.linalg.solve(bradford, scale[:, None] * (bradford @ matrix))
    return matrix


def rgb_to_lms(primaries, white):
    return RGB709_TO_LMS @ np.linalg.solve(rgb_to_xyz(BT709, D65), rgb_to_xyz(primaries, white))


def first_root(w, d):
    # The channel at L=1 is w . (1 + S*d)^3. Solve in 1/S so the leading
    # coefficient is always the white channel, even when the cubic term vanishes.
    companion = np.zeros((len(d), 3, 3))
    companion[:, 1, 0] = companion[:, 2, 1] = 1
    companion[:, 0, :] = -np.column_stack((3 * (d @ w), 3 * (d**2 @ w), d**3 @ w)) / w.sum()
    roots = np.linalg.eigvals(companion)
    inverse = np.where(abs(roots.imag) < 1e-8, roots.real, 0).max(axis=1)
    return np.divide(1, inverse, out=np.full_like(inverse, np.inf), where=inverse > 0)


def sample_cusps(primaries, white, count):
    inverse = np.linalg.inv(rgb_to_lms(primaries, white))
    h = np.arange(count) * (2 * np.pi / count)
    d = np.column_stack((np.cos(h), np.sin(h))) @ AB_TO_LMS_ROOT.T
    s = np.minimum.reduce([first_root(w, d) for w in inverse])
    if not np.isfinite(s).all():
        raise ValueError("Unbounded saturation on a sampled ray")
    rgb = ((1 + s[:, None] * d)**3) @ inverse.T
    lightness = 1 / np.cbrt(rgb.max(axis=1))
    return np.column_stack((np.degrees(h), lightness, lightness * s, s))


def refine(w, d, seed):
    p = 1 + seed[:, None] * d
    f = (p**3) @ w
    f1 = 3 * ((p**2 * d) @ w)
    f2 = 6 * ((p * d**2) @ w)
    denom = f1**2 - .5 * f * f2
    s = seed - f * f1 / denom
    q = 1 + s[:, None] * d
    # Derivative of the channel residual after a Halley step, w.r.t. the seed.
    ds = (f / denom)**2 * (.75 * f2**2 - 3 * f1 * (d**3 @ w))
    return s, (q**3) @ w, 3 * ((q**2 * d) @ w) * ds


def fit_sector(w, start, end, tangent=None):
    arc = (end - start) % (2 * np.pi)
    if not 0 < arc < np.pi:
        raise ValueError("This gamut does not have three ordered hue sectors")
    h = start + np.linspace(0, arc, 1000)
    a, b = np.cos(h), np.sin(h)
    hue = np.column_stack((a, b))
    # Both endpoint directions must give dot(normal, hue) = 1.
    normal = np.linalg.solve(hue[[0, -1]], np.ones(2))
    basis = np.column_stack((np.ones_like(a), a, b, a*a, a*b))
    if tangent is not None:
        basis = np.column_stack((basis, np.sqrt(np.maximum(0, hue @ tangent))))
    d = hue @ AB_TO_LMS_ROOT.T
    target = first_root(w, d)
    if not np.isfinite(target).all():
        raise ValueError("No positive root in this sector")
    k = np.linalg.lstsq(basis, target, rcond=None)[0]

    # Minimize the mean tenth power of the channel residual AFTER one Halley
    # step, like Ottosson. Scale out the peak error to keep small residuals useful.
    for _ in range(80):
        _, error, slope = refine(w, d, basis @ k)
        scale = max(abs(error))
        if scale < 1e-12:
            break
        weights = (error / scale)**4
        step = np.linalg.lstsq((weights * slope)[:, None] * basis, weights * error, rcond=None)[0]
        loss = np.mean((error / scale)**10)
        for i in range(12):
            trial = k - step * 2.0**-i
            _, residual, _ = refine(w, d, basis @ trial)
            if np.mean((residual / scale)**10) < loss:
                k = trial
                break
        else:
            break
    s, error, _ = refine(w, d, basis @ k)
    return normal, k, max(abs(s - target)), max(abs(error))


def generate(primaries, white=D65, polynomial_only=False):
    forward = rgb_to_lms(primaries, white)
    inverse = np.linalg.inv(forward)
    lab = LMS_ROOT_TO_LAB @ np.cbrt(forward)
    h = np.arctan2(lab[2], lab[1])
    # Near blue, two R=0 roots can merge. S then varies like the square root
    # of the angular distance from that tangent. Sample the G-B edge offline.
    edge = np.cbrt(np.linspace(forward[:, 1], forward[:, 2], 65537)) @ LMS_ROOT_TO_LAB.T
    turn = np.unwrap(np.arctan2(edge[:, 2], edge[:, 1])).max()
    tangent = np.array([np.sin(turn), -np.cos(turn)])
    fits = [fit_sector(w, h[(i+1) % 3], h[(i+2) % 3], tangent if i == 0 and not polynomial_only else None)
            for i, w in enumerate(inverse)]
    normals, coefficients, errors, residuals = zip(*fits)
    k = np.array([row[:5] for row in coefficients])
    if not np.isfinite(k).all() or max(errors) > .025:
        raise ValueError("Poor fit for these primaries")
    blue_s = np.linalg.norm(lab[1:, 2]) / lab[0, 2]
    blue_term = np.array([*tangent, 0 if polynomial_only else coefficients[0][5], blue_s])
    return forward, inverse, np.array(normals), k, blue_term, np.array(errors), np.array(residuals)


def emit(name, primaries, white, polynomial_only):
    forward, inverse, normals, k, blue_term, errors, residuals = generate(primaries, white, polynomial_only)
    print(f"// {name}   max |S error| {errors}   max |channel residual at L=1| {residuals}")
    print(f"static const Gamut gamut_{name} = {{")
    for block in (forward, inverse, normals, k[:, 0], k[:, 1:], blue_term):
        rows = [", ".join(f"{v: .10f}f" for v in row) for row in np.atleast_2d(block)]
        print("\t{ " + ",\n\t  ".join(rows) + " },")
    print("};")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--primaries", nargs=6, type=float, metavar=("Rx", "Ry", "Gx", "Gy", "Bx", "By"))
    parser.add_argument("--white", nargs=2, type=float, default=D65, metavar=("Wx", "Wy"))
    parser.add_argument("--name", default="custom")
    parser.add_argument("--polynomial-only", action="store_true", help="Use only Ottosson's five seed terms")
    parser.add_argument("--cusp-samples", type=int, metavar="N", help="Print N uniformly spaced hue samples as CSV")
    args = parser.parse_args()
    try:
        if args.cusp_samples is not None:
            if not args.primaries or args.cusp_samples < 1:
                parser.error("--cusp-samples needs --primaries and a positive sample count")
            samples = sample_cusps(args.primaries, args.white, args.cusp_samples)
            np.savetxt(sys.stdout, samples, delimiter=",", header="hue_degrees,L,C,S", comments="", fmt="%.12g")
        elif args.primaries:
            emit(args.name, args.primaries, args.white, args.polynomial_only)
        else:
            emit("bt709", BT709, args.white, args.polynomial_only)
            emit("bt2020", BT2020, args.white, args.polynomial_only)
    except (ValueError, np.linalg.LinAlgError) as exc:
        parser.error(f"{exc}. For gamuts without a reliable fit try --cusp-samples 4096.")
