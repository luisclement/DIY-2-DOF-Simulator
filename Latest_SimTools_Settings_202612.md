## SimTools 2DOF Axis Assignment (LMU / ACC)

Profile tuned for stiffly sprung race cars (GT3, GTE, Hypercars) in VR. Motors are mirrored (`Axis1a_M1_Right` and `Axis2a_M2_Left`), so longitudinal/vertical forces use opposite directions and lateral tilting forces share the same direction.

| Force | Axis1a (M1_Right) Dir | Axis2a (M2_Left) Dir | Allocation (%) | Filter (`Flt`) | Notes |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **Surge** | Inverted | Normal | **30%** | Off | Primary braking and shift kick cues |
| **Sway** | Normal | Normal | **30%** | On / Low | Primary lateral cornering G-force (prefer Tuning Center over heavy smoothing) |
| **Pitch** | Inverted | Normal | **15%** | Off | Elevation changes kept moderate for VR head stability |
| **Heave** | Inverted | Normal | **15%** | On | Suspension compression and kerb detail (light smoothing to tame spikes) |
| **Roll** | Normal | Normal | **10%** | Off | Subtle road camber/kerb tilt without fighting Sway |
| **Traction Loss** | — | — | **0%** | — | Disabled on 2DOF to avoid muddying lateral Sway/Roll cues |
| **Total** | | | **100%** | | Zero-clipping baseline (safe headroom up to ~110–115%) |