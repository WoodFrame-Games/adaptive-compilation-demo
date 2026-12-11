// Rust implementation of the raymarch kernel for the adaptive compilation demo.
// Exported with C ABI so the Win32 host can benchmark it alongside its C++ kernels.
// Generated source is copied to generated/rust_kernel.rs at runtime.
#[repr(C)]
pub struct KParams {
    fx: i32, fy: i32, fd: i32, speed: i32,
    shift: i32, seed: i32, maxit: i32,
}

#[inline(always)]
fn dot(a: (f32, f32, f32), b: (f32, f32, f32)) -> f32 {
    a.0 * b.0 + a.1 * b.1 + a.2 * b.2
}

#[inline(always)]
fn norm(a: (f32, f32, f32)) -> (f32, f32, f32) {
    let l = 1.0 / dot(a, a).sqrt();
    (a.0 * l, a.1 * l, a.2 * l)
}

#[inline(always)]
fn cross(a: (f32, f32, f32), b: (f32, f32, f32)) -> (f32, f32, f32) {
    (a.1 * b.2 - a.2 * b.1, a.2 * b.0 - a.0 * b.2, a.0 * b.1 - a.1 * b.0)
}

#[inline(always)]
fn palette(idx: i32) -> u32 {
    let i = (idx & 255) as f32 / 256.0;
    let tau = 6.28318530718_f32;
    let r = (128.0 + 127.0 * (tau * i * 4.0).sin()) as u8;
    let g = (128.0 + 127.0 * (tau * (i * 4.0 + 0.33)).sin()) as u8;
    let b = (128.0 + 127.0 * (tau * (i * 4.0 + 0.66)).sin()) as u8;
    0xFF00_0000u32 | ((b as u32) << 16) | ((g as u32) << 8) | (r as u32)
}

#[inline(always)]
fn map(q: (f32, f32, f32), sa: f32, ca: f32, bob: f32, orb_y: f32) -> f32 {
    let ground = q.1 + 1.0;

    let bx = q.0 * ca - q.2 * sa;
    let by = q.1 + bob;
    let bz = q.0 * sa + q.2 * ca;
    let abx = bx.abs() - 0.8;
    let aby = by.abs() - 0.8;
    let abz = bz.abs() - 0.8;
    let ax = abx.max(0.0);
    let ay = aby.max(0.0);
    let az = abz.max(0.0);
    let mx = abx.max(aby.max(abz));
    let box_d = (ax * ax + ay * ay + az * az).sqrt() + mx.min(0.0) - 0.2;

    let rx = q.0 * ca + q.2 * sa;
    let ry = q.1 + 0.2;
    let rz = -q.0 * sa + q.2 * ca;
    let rad = (rx * rx + rz * rz).sqrt() - 1.4;
    let tor = (rad * rad + ry * ry).sqrt() - 0.35;

    let sx = q.0 - 1.8 * sa;
    let sy = q.1 - orb_y;
    let sz = q.2 - 1.8 * ca;
    let sph = (sx * sx + sy * sy + sz * sz).sqrt() - 0.45;

    ground.min(box_d.min(tor.min(sph)))
}

#[inline(always)]
fn normal(q: (f32, f32, f32), sa: f32, ca: f32, bob: f32, orb: f32) -> (f32, f32, f32) {
    let e = 0.002_f32;
    let n = (
        map((q.0 + e, q.1, q.2), sa, ca, bob, orb) - map((q.0 - e, q.1, q.2), sa, ca, bob, orb),
        map((q.0, q.1 + e, q.2), sa, ca, bob, orb) - map((q.0, q.1 - e, q.2), sa, ca, bob, orb),
        map((q.0, q.1, q.2 + e), sa, ca, bob, orb) - map((q.0, q.1, q.2 - e), sa, ca, bob, orb),
    );
    norm(n)
}

#[inline(always)]
fn shadow(o: (f32, f32, f32), dir: (f32, f32, f32), sa: f32, ca: f32,
          bob: f32, orb: f32, steps: i32) -> f32 {
    let mut res = 1.0_f32;
    let mut t = 0.05_f32;
    for _ in 0..steps {
        let h = map((o.0 + dir.0 * t, o.1 + dir.1 * t, o.2 + dir.2 * t), sa, ca, bob, orb);
        res = res.min(8.0 * h / t);
        t += h.max(0.02).min(0.3);
        if res < 0.005 || t > 8.0 { break; }
    }
    res.max(0.0).min(1.0)
}

fn raymarch_impl<const U: usize>(dst: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                 frame: i32, p: &KParams) {
    let anim = frame as f32 * 0.01 * p.speed as f32;
    let sa = anim.sin();
    let ca = anim.cos();
    let bob = 0.3 * anim.sin();
    let orb_y = 0.2 + 0.6 * (anim * 1.3).cos();
    let ro = (4.0 * sa, 1.5 + 0.5 * (anim * 0.7).sin(), 4.0 * ca);
    let fwd = norm((-ro.0, -ro.1, -ro.2));
    let right = norm(cross(fwd, (0.0, 1.0, 0.0)));
    let up = cross(right, fwd);
    let light = norm((0.6, 0.8, -0.4));
    let steps = p.fx;
    let shadow_steps = p.fy;
    let inv_h = 1.6 / h as f32;
    let mut pal = [0u32; 256];
    for k in 0..256 { pal[k] = palette(k as i32); }

    unsafe {
        for y in y0..y1 {
            let row = dst.add((y as usize) * (w as usize));
            let vv = (y as f32 - h as f32 * 0.5) * inv_h;
            for x in 0..w {
                let uu = (x as f32 - w as f32 * 0.5) * inv_h;
                let rd = norm((
                    fwd.0 + right.0 * uu + up.0 * vv,
                    fwd.1 + right.1 * uu + up.1 * vv,
                    fwd.2 + right.2 * uu + up.2 * vv,
                ));

                let mut t = 0.0_f32;
                let mut hit = false;
                let mut i = 0;
                while i < steps {
                    let mut u: i32 = 0;
                    while u < U as i32 && i + u < steps {
                        let pos = (ro.0 + rd.0 * t, ro.1 + rd.1 * t, ro.2 + rd.2 * t);
                        let d = map(pos, sa, ca, bob, orb_y);
                        if d < 0.0015 { hit = true; break; }
                        t += d * 0.85;
                        if t > 25.0 { break; }
                        u += 1;
                    }
                    i += U as i32;
                    if hit || t > 25.0 { break; }
                }

                let color = if hit {
                    let pos = (ro.0 + rd.0 * t, ro.1 + rd.1 * t, ro.2 + rd.2 * t);
                    let n = normal(pos, sa, ca, bob, orb_y);
                    let diff = dot(n, light).max(0.0);
                    let sh = shadow((pos.0 + n.0 * 0.01, pos.1 + n.1 * 0.01, pos.2 + n.2 * 0.01),
                                    light, sa, ca, bob, orb_y, shadow_steps);
                    let nl = 2.0 * dot(n, light);
                    let refl = (nl * n.0 - light.0, nl * n.1 - light.1, nl * n.2 - light.2);
                    let spec = (-dot(rd, refl)).max(0.0).powf(16.0);
                    let fog = (-t * 0.05).exp();
                    let idx = ((pos.0 * 2.0 + pos.2 * 1.5 + pos.1 + frame as f32 * 0.01) * 32.0)
                        .abs() as i32 & 255;
                    let c = pal[(idx & 255) as usize];
                    let lum = (0.12 + 0.9 * diff * sh + 0.5 * spec) * fog;
                    let r = ((c & 255) as f32 * lum) as u32;
                    let g = (((c >> 8) & 255) as f32 * lum) as u32;
                    let b = (((c >> 16) & 255) as f32 * lum) as u32;
                    0xFF00_0000u32 | (b.min(255) << 16) | (g.min(255) << 8) | r.min(255)
                } else {
                    let idx = ((uu + vv + frame as f32 * 0.01) * 120.0).abs() as i32 & 255;
                    let c = pal[(idx & 255) as usize];
                    let sky = 0.28 + 0.12 * rd.1;
                    let r = ((c & 255) as f32 * sky) as u32;
                    let g = (((c >> 8) & 255) as f32 * sky) as u32;
                    let b = (((c >> 16) & 255) as f32 * sky) as u32;
                    0xFF00_0000u32 | (b.min(255) << 16) | (g.min(255) << 8) | r.min(255)
                };
                *row.add(x as usize) = color;
            }
        }
    }
}

#[no_mangle]
pub extern "C" fn rust_raymarch0(dst: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                 frame: i32, p: *const KParams) {
    raymarch_impl::<1>(dst, w, h, y0, y1, frame, unsafe { &*p });
}
#[no_mangle]
pub extern "C" fn rust_raymarch1(dst: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                 frame: i32, p: *const KParams) {
    raymarch_impl::<2>(dst, w, h, y0, y1, frame, unsafe { &*p });
}
#[no_mangle]
pub extern "C" fn rust_raymarch2(dst: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                 frame: i32, p: *const KParams) {
    raymarch_impl::<4>(dst, w, h, y0, y1, frame, unsafe { &*p });
}
#[no_mangle]
pub extern "C" fn rust_raymarch3(dst: *mut u32, w: i32, h: i32, y0: i32, y1: i32,
                                 frame: i32, p: *const KParams) {
    raymarch_impl::<8>(dst, w, h, y0, y1, frame, unsafe { &*p });
}
