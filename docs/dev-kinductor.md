# Kinetic Inductor

Module name: `kinductor`

A `kinductor` instance is a two-terminal nonlinear inductor with the current dependence of the kinetic inductance of a thin superconducting film. Its incremental inductance grows quadratically with the current through it:

$$L(I) = l\left[1 + \left(\frac{I}{I^*}\right)^2\right]$$

The model is written in terms of the flux, which is the integral of $L(I)$ over the current. This keeps the device conservative, so the same flux function gives the small-signal inductance and the harmonics of a large signal:

$$\Phi(I) = l\left(I + \frac{I^3}{3 I^{*2}}\right), \qquad V = \frac{d\Phi}{dt}$$

The flux is an odd function of the current. Around a DC bias $I_0$ and for a small deviation $\delta$ it expands to

$$\Phi(I_0 + \delta) = \Phi(I_0) + l\left(1 + \frac{I_0^2}{I^{*2}}\right)\delta + l\,\frac{I_0}{I^{*2}}\,\delta^2 + \frac{l}{3 I^{*2}}\,\delta^3$$

At $I_0 = 0$ only the cubic term is left, which gives four-wave mixing. A DC bias adds the quadratic term and with it three-wave mixing.

## Terminals

Both terminals must be connected: `A B`.

| Terminal | Role |
|----------|------|
| `A` | Positive terminal, the current flows from `A` to `B` |
| `B` | Negative terminal |

## Parameters

| Parameter | Type | Default | Description |
|-----------|------|---------|-------------|
| `l` | real | 100p | Linear inductance (H), $l > 0$. |
| `istar` | real | 1m | Current scale of the nonlinearity (A), $I^* > 0$. The inductance has doubled at $|I| = I^*$. |

## Output variables

| Variable | Description |
|----------|-------------|
| `flux` | Flux $\Phi$ of the inductor (Vs) |

## Notes

The model has no loss and no noise. The inductance follows the instantaneous current, so the device has no memory and no frequency dependence of its own. The quadratic law is the leading term of the usual current expansion of the kinetic inductance, so it is meant for currents well below the critical current of the film [1]. $I^*$ is comparable to the critical current [1].

$L(I)$ is the incremental inductance, so $V = L(I)\,dI/dt$. This is the convention of [1], where the nonlinearity makes a voltage term $I^2\,dI/dt$ that generates the third harmonic. A fit that defines the secant inductance $\Phi/I$ instead has $I^*$ larger by a factor $\sqrt{3}$, because then the incremental inductance is $l\,(1 + 3 I^2/I^{*2})$.

The device is one lumped inductance with a nonlinear part that is a fixed share of it. For a wire with a geometric inductance $L_g$ and a kinetic inductance $L_k(0)$ at zero current, the total inductance is $L_g + L_k(0)\left[1 + (I/I_k^*)^2\right]$. Use $l = L_g + L_k(0)$ and $I^* = I_k^*\sqrt{(L_g + L_k(0))/L_k(0)}$. The share $\alpha = L_k(0)/(L_g + L_k(0))$ then sets the nonlinearity as $\alpha/I_k^{*2}$ [1]. For a thin film at low temperature the Mattis-Bardeen result gives $L_k(0) = \hbar R_n/(\pi\Delta)$ for a wire with normal state resistance $R_n$ and gap $\Delta$ [1, 2]. Close to the depairing current the kinetic inductance rises faster than the quadratic law, which this model does not describe [3]. The default values of `l` and `istar` are round numbers for illustration and do not describe a particular film.

## Example

A DC current through a `kinductor` and a small-signal analysis at 1 GHz. The reactance gives the incremental inductance, here $L(2\,\text{mA}) = 100\,\text{pH} \cdot (1 + (2/7)^2)$.

```text
Kinetic inductor under DC bias

ground 0

load "kinductor.osdi"

model isource isource
model kind kinductor

ib (0 1) isource dc=2m mag=1
k1 (1 0) kind l=100p istar=7m

control
  abort always
  analysis ac1 ac values=[1G]
endc
```

## References

1. B. H. Eom, P. K. Day, H. G. LeDuc and J. Zmuidzinas, "A wideband, low-noise superconducting amplifier with high dynamic range", Nature Physics 8, 623 (2012). [doi:10.1038/nphys2356](https://doi.org/10.1038/nphys2356)
2. D. C. Mattis and J. Bardeen, "Theory of the anomalous skin effect in normal and superconducting metals", Physical Review 111, 412 (1958). [doi:10.1103/PhysRev.111.412](https://doi.org/10.1103/PhysRev.111.412)
3. J. R. Clem and V. G. Kogan, "Kinetic impedance and depairing in thin and narrow superconducting films", Physical Review B 86, 174521 (2012). [doi:10.1103/PhysRevB.86.174521](https://doi.org/10.1103/PhysRevB.86.174521)
