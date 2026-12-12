//! Minimal BGR image type: decoding client payloads, cropping and bilinear resizing.

use anyhow::{bail, ensure, Result};

/// 8-bit BGR image, rows tightly packed.
#[derive(Clone)]
pub struct Image {
    pub width: usize,
    pub height: usize,
    pub data: Vec<u8>,
}

impl Image {
    /// Decodes a raw frame (`bgr24`, `rgb24`, `bgra32`, `rgba32`) or, without a format, a BMP.
    pub fn decode(body: &[u8], width: usize, height: usize, format: Option<&str>) -> Result<Image> {
        let Some(format) = format else { return Self::decode_bmp(body) };
        let (bpp, rgb_order) = match format.to_ascii_lowercase().as_str() {
            "bgr24" => (3, false),
            "rgb24" => (3, true),
            "bgra32" => (4, false),
            "rgba32" => (4, true),
            other => bail!("unsupported X-Image-Format '{other}'"),
        };
        ensure!(width > 0 && height > 0, "missing X-Image-Width/X-Image-Height");
        ensure!(body.len() >= width * height * bpp, "truncated {format} payload: {} bytes", body.len());
        if bpp == 3 && !rgb_order {
            return Ok(Image { width, height, data: body[..width * height * 3].to_vec() });
        }
        let mut data = Vec::with_capacity(width * height * 3);
        for px in body[..width * height * bpp].chunks_exact(bpp) {
            if rgb_order {
                data.extend_from_slice(&[px[2], px[1], px[0]]);
            } else {
                data.extend_from_slice(&px[..3]);
            }
        }
        Ok(Image { width, height, data })
    }

    /// 24/32-bit uncompressed BMP (what older clients sent).
    fn decode_bmp(b: &[u8]) -> Result<Image> {
        ensure!(b.len() >= 54 && &b[..2] == b"BM", "payload is neither a raw frame nor a BMP");
        let u32_at = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
        let offset = u32_at(10) as usize;
        let width = u32_at(18) as i32;
        let height = u32_at(22) as i32;
        let bpp = u16::from_le_bytes([b[28], b[29]]) as usize / 8;
        ensure!(width > 0 && height != 0 && (bpp == 3 || bpp == 4), "unsupported BMP layout");
        let (w, h) = (width as usize, height.unsigned_abs() as usize);
        let stride = (w * bpp + 3) & !3;
        ensure!(b.len() >= offset + stride * h, "truncated BMP");
        let mut data = Vec::with_capacity(w * h * 3);
        for y in 0..h {
            let src_row = if height > 0 { h - 1 - y } else { y }; // positive height = bottom-up
            let row = &b[offset + src_row * stride..][..w * bpp];
            for px in row.chunks_exact(bpp) {
                data.extend_from_slice(&px[..3]);
            }
        }
        Ok(Image { width: w, height: h, data })
    }

    /// Copies the rectangle [x0, x1) x [y0, y1) (clamped to the image).
    pub fn crop(&self, x0: usize, y0: usize, x1: usize, y1: usize) -> Image {
        let (x1, y1) = (x1.min(self.width), y1.min(self.height));
        let (w, h) = (x1.saturating_sub(x0), y1.saturating_sub(y0));
        let mut data = Vec::with_capacity(w * h * 3);
        for y in y0..y0 + h {
            data.extend_from_slice(&self.data[(y * self.width + x0) * 3..][..w * 3]);
        }
        Image { width: w, height: h, data }
    }

    /// Bilinear resize with pixel-center alignment (matches OpenCV's INTER_LINEAR).
    pub fn resize(&self, width: usize, height: usize) -> Image {
        let axis = |dst: usize, src: usize| -> Vec<(usize, usize, f32)> {
            let scale = src as f32 / dst as f32;
            (0..dst)
                .map(|i| {
                    let f = ((i as f32 + 0.5) * scale - 0.5).max(0.0);
                    let i0 = (f as usize).min(src - 1);
                    (i0, (i0 + 1).min(src - 1), f - i0 as f32)
                })
                .collect()
        };
        let xs = axis(width, self.width);
        let ys = axis(height, self.height);
        let mut data = vec![0u8; width * height * 3];
        for (y, &(y0, y1, fy)) in ys.iter().enumerate() {
            let (r0, r1) = (&self.data[y0 * self.width * 3..], &self.data[y1 * self.width * 3..]);
            for (x, &(x0, x1, fx)) in xs.iter().enumerate() {
                for c in 0..3 {
                    let top = r0[x0 * 3 + c] as f32 * (1.0 - fx) + r0[x1 * 3 + c] as f32 * fx;
                    let bottom = r1[x0 * 3 + c] as f32 * (1.0 - fx) + r1[x1 * 3 + c] as f32 * fx;
                    data[(y * width + x) * 3 + c] = (top * (1.0 - fy) + bottom * fy + 0.5) as u8;
                }
            }
        }
        Image { width, height, data }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decodes_raw_formats() {
        let rgba = [1u8, 2, 3, 255, 4, 5, 6, 255];
        let img = Image::decode(&rgba, 2, 1, Some("rgba32")).unwrap();
        assert_eq!(img.data, vec![3, 2, 1, 6, 5, 4]);
        assert!(Image::decode(&rgba, 4, 1, Some("bgr24")).is_err());
    }

    #[test]
    fn resize_and_crop() {
        let img = Image { width: 2, height: 2, data: vec![0, 0, 0, 255, 255, 255, 0, 0, 0, 255, 255, 255] };
        let big = img.resize(4, 4);
        assert_eq!((big.width, big.height), (4, 4));
        assert_eq!(big.data[0], 0);
        assert_eq!(big.data[3 * 3], 255);
        let c = big.crop(2, 0, 4, 1);
        assert_eq!((c.width, c.height), (2, 1));
    }
}
