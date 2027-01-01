use anyhow::{ensure, Result};
use base64::{engine::general_purpose::STANDARD, Engine};

const DATA: usize = 528;

fn channels(pixel: u16) -> [u16; 3] {
    [pixel & 31, pixel >> 5 & 31, pixel >> 10 & 31]
}

pub fn encode(width: usize, height: usize, pixels: &str, background: bool) -> Result<Vec<u8>> {
    ensure!(
        if background {
            width == 512 && height == 240
        } else {
            width > 0 && width <= 256 && width.is_multiple_of(4) && height > 0 && height <= 200
        },
        "Invalid image dimensions"
    );
    let rgba = STANDARD.decode(pixels)?;
    ensure!(rgba.len() == width * height * 4, "Invalid canvas data");
    let mut counts = [0u32; 32768];
    let mut colors = Vec::with_capacity(width * height);
    let mut below = vec![[0i32; 3]; width + 2];
    let mut line = below.clone();
    for row in rgba.chunks_exact(width * 4) {
        std::mem::swap(&mut below, &mut line);
        below.fill([0; 3]);
        let mut right = [0; 3];
        for (x, pixel) in row.chunks_exact(4).enumerate() {
            let mut color = 0u16;
            for c in 0..3 {
                let want = i32::from(pixel[c]) * 16 + line[x + 1][c] + right[c];
                let value = ((want * 31 + 2040) / 4080).clamp(0, 31);
                let error = want - value * 4080 / 31;
                right[c] = (error * 7).div_euclid(16);
                below[x][c] += (error * 3).div_euclid(16);
                below[x + 1][c] += (error * 5).div_euclid(16);
                below[x + 2][c] += error.div_euclid(16);
                color |= (value as u16) << (5 * c);
            }
            counts[color as usize] += 1;
            colors.push(color);
        }
    }
    let initial: Vec<_> = (0..32768u16).filter(|&p| counts[p as usize] != 0).collect();
    let mut boxes = vec![box_score(initial, &counts)];
    while boxes.len() < 256 {
        let i = (0..boxes.len()).max_by_key(|&i| boxes[i].0).unwrap();
        if boxes[i].0 == 0 {
            break;
        }
        let (_, axis, mut members) = boxes.swap_remove(i);
        members.sort_by_key(|&p| channels(p)[axis]);
        let half = members
            .iter()
            .map(|&p| counts[p as usize])
            .sum::<u32>()
            .div_ceil(2);
        let mut seen = 0;
        let split = members
            .iter()
            .take(members.len() - 1)
            .position(|&p| {
                seen += counts[p as usize];
                seen >= half
            })
            .map_or(members.len() - 1, |i| i + 1);
        let right = members.split_off(split);
        boxes.push(box_score(members, &counts));
        boxes.push(box_score(right, &counts));
    }
    let mut palette = [0x8000u16; 256];
    let mut index = [0u8; 32768];
    for (i, (_, _, members)) in boxes.into_iter().enumerate() {
        let mut sum = [0u32; 3];
        let mut n = 0;
        for p in members {
            let count = counts[p as usize];
            n += count;
            for (c, v) in channels(p).into_iter().enumerate() {
                sum[c] += u32::from(v) * count;
            }
            index[p as usize] = i as u8;
        }
        let average = sum.map(|v| ((v + n / 2) / n) as u16);
        let color = average[0] | average[1] << 5 | average[2] << 10;
        if color != 0 {
            palette[i] = color;
        }
    }
    let mut blob = vec![0; 16];
    blob[..4].copy_from_slice(b"MCV1");
    blob[4..6].copy_from_slice(&(width as u16).to_le_bytes());
    blob[6..8].copy_from_slice(&(height as u16).to_le_bytes());
    for color in palette {
        blob.extend_from_slice(&color.to_le_bytes());
    }
    blob.extend(colors.into_iter().map(|p| index[p as usize]));
    if background {
        let checksum = blob[16..].iter().fold(0x811c9dc5u32, |sum, &b| {
            (sum ^ u32::from(b)).wrapping_mul(0x01000193)
        });
        blob[8..12].copy_from_slice(&checksum.to_le_bytes());
    }
    Ok(blob)
}

fn box_score(members: Vec<u16>, counts: &[u32]) -> (u64, usize, Vec<u16>) {
    let mut low = [31; 3];
    let mut high = [0; 3];
    let mut count = 0u64;
    for &p in &members {
        for (c, v) in channels(p).into_iter().enumerate() {
            low[c] = low[c].min(v);
            high[c] = high[c].max(v);
        }
        count += u64::from(counts[p as usize]);
    }
    let spread = [
        (high[0] - low[0]) * 3,
        (high[1] - low[1]) * 4,
        (high[2] - low[2]) * 2,
    ];
    let axis = (0..3).max_by_key(|&c| spread[c]).unwrap();
    let score = u64::from(spread[axis]).pow(2) * count;
    (score, axis, members)
}

pub fn png(blob: &[u8]) -> Result<Vec<u8>> {
    if blob.is_empty() {
        return Ok(Vec::new());
    }
    ensure!(
        blob.len() >= DATA && &blob[..4] == b"MCV1",
        "Invalid MCV image"
    );
    let width = u16::from_le_bytes([blob[4], blob[5]]) as u32;
    let height = u16::from_le_bytes([blob[6], blob[7]]) as u32;
    ensure!(
        width > 0
            && height > 0
            && u64::from(width) * u64::from(height) == (blob.len() - DATA) as u64,
        "Invalid MCV dimensions"
    );
    let palette: Vec<_> = blob[16..DATA]
        .chunks_exact(2)
        .flat_map(|p| channels(u16::from_le_bytes([p[0], p[1]])).map(|v| (v * 255 / 31) as u8))
        .collect();
    let mut out = Vec::new();
    {
        let mut encoder = png::Encoder::new(&mut out, width, height);
        encoder.set_color(png::ColorType::Indexed);
        encoder.set_depth(png::BitDepth::Eight);
        encoder.set_palette(palette);
        encoder.write_header()?.write_image_data(&blob[DATA..])?;
    }
    Ok(out)
}
