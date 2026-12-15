// Copyright (C) 2026 Donghun Jeon.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

//! /dev/wasm/crc32: a wasmrm guest written in Rust.
//!
//!   echo -n 123456789 > /dev/wasm/crc32
//!   cat /dev/wasm/crc32            -> crc32=cbf43926 bytes=9
//!   echo -n reset > /dev/wasm/crc32
//!
//! Bytes written to the device are folded into a running CRC-32 (the IEEE
//! polynomial, as used by zlib and Ethernet); reading returns the checksum of
//! everything written so far.
//!
//! The module is `no_std` and imports nothing. It cannot open a file, read
//! the clock or reach any other part of the system: all it has is the I/O
//! buffer that wasmrm fills and drains.
//!
//!   cargo build --release --target wasm32-unknown-unknown
//!   wasmrm /dev/wasm/crc32 target/wasm32-unknown-unknown/release/crc32dev.wasm
#![no_std]

use core::ptr::addr_of_mut;

const BUF_SIZE: usize = 4096;

struct Device {
    io: [u8; BUF_SIZE],
    crc: u32,
    bytes: u64,
    report: [u8; 48],
    report_len: usize,
}

// wasmrm serves one request at a time, so there is exactly one caller.
static mut DEV: Device = Device {
    io: [0; BUF_SIZE],
    crc: 0xffff_ffff,
    bytes: 0,
    report: [0; 48],
    report_len: 0,
};

fn dev() -> &'static mut Device {
    unsafe { &mut *addr_of_mut!(DEV) }
}

fn crc32_update(mut crc: u32, data: &[u8]) -> u32 {
    for &byte in data {
        crc ^= byte as u32;
        for _ in 0..8 {
            crc = if crc & 1 != 0 { (crc >> 1) ^ 0xedb8_8320 } else { crc >> 1 };
        }
    }
    crc
}

/// Appends text to a fixed buffer; there is no allocator in this module.
struct Line<'a> {
    buf: &'a mut [u8],
    len: usize,
}

impl Line<'_> {
    fn text(&mut self, s: &str) {
        for &b in s.as_bytes() {
            self.buf[self.len] = b;
            self.len += 1;
        }
    }
    fn hex32(&mut self, v: u32) {
        for shift in (0..8).rev() {
            let nibble = ((v >> (shift * 4)) & 0xf) as usize;
            self.buf[self.len] = b"0123456789abcdef"[nibble];
            self.len += 1;
        }
    }
    fn decimal(&mut self, mut v: u64) {
        let mut digits = [0u8; 20];
        let mut n = 0;
        loop {
            digits[n] = b'0' + (v % 10) as u8;
            n += 1;
            v /= 10;
            if v == 0 {
                break;
            }
        }
        while n > 0 {
            n -= 1;
            self.buf[self.len] = digits[n];
            self.len += 1;
        }
    }
}

#[no_mangle]
pub extern "C" fn rm_buf() -> i32 {
    dev().io.as_mut_ptr() as i32
}

#[no_mangle]
pub extern "C" fn rm_buf_size() -> i32 {
    BUF_SIZE as i32
}

/// The host has put `len` bytes from the client into the I/O buffer.
#[no_mangle]
pub extern "C" fn rm_write(_offset: i64, len: i32) -> i32 {
    let d = dev();
    // Indexing is bounds checked: a bad `len` panics, the panic aborts, and
    // the host sees a trap instead of a corrupted device.
    let data = &d.io[..len as usize];
    if data == b"reset" || data == b"reset\n" {
        d.crc = 0xffff_ffff;
        d.bytes = 0;
    } else {
        d.crc = crc32_update(d.crc, data);
        d.bytes += data.len() as u64;
    }
    len
}

/// Put up to `max` bytes of the report, starting at `offset`, into the I/O
/// buffer. Returning 0 is end of file.
#[no_mangle]
pub extern "C" fn rm_read(offset: i64, max: i32) -> i32 {
    let d = dev();
    if offset == 0 {
        // One snapshot per pass over the "file"
        let (crc, bytes) = (d.crc ^ 0xffff_ffff, d.bytes);
        let mut line = Line { buf: &mut d.report, len: 0 };
        line.text("crc32=");
        line.hex32(crc);
        line.text(" bytes=");
        line.decimal(bytes);
        line.text("\n");
        d.report_len = line.len;
    }
    let start = offset as usize;
    if offset < 0 || start >= d.report_len {
        return 0;
    }
    let n = core::cmp::min(max as usize, d.report_len - start);
    d.io[..n].copy_from_slice(&d.report[start..start + n]);
    n as i32
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    core::arch::wasm32::unreachable()
}
