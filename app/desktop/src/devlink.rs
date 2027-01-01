//! PSXDevLink v1 host upload over the adapter's second USB CDC interface.
use anyhow::{bail, ensure, Context, Result};
use serialport::{ClearBuffer, SerialPort, SerialPortType};
use std::collections::{BTreeMap, VecDeque};
use std::io::{self, ErrorKind};
use std::time::{Duration, Instant};

const PACKET_MAX: usize = 235;
const PACKET_HEADER: usize = 12;
const RECORD_MAX: usize = PACKET_MAX + 9;
pub const EXE_MAX: usize = 2 * 1024 * 1024;
const REPLY_TIMEOUT: Duration = Duration::from_secs(5);
const UPLOAD_TIMEOUT: Duration = Duration::from_secs(120);
const PING: u16 = 2;
const BEGIN: u16 = 0x100;
const DATA: u16 = 0x101;
const END: u16 = 0x102;
const EXECUTE: u16 = 0x104;

pub fn ports() -> Result<Vec<String>> {
    let ports = serialport::available_ports().context("Could not list serial ports")?;
    let mut adapters = BTreeMap::new();
    for port in ports {
        let SerialPortType::UsbPort(usb) = port.port_type else {
            continue;
        };
        let Some(serial) = usb.serial_number.filter(|s| s.ends_with("-DL")) else {
            continue;
        };
        // Use the macOS callout device and leave the firmware command port alone.
        if port.port_name.starts_with("/dev/tty.") || usb.interface == Some(0) {
            continue;
        }
        let number = port
            .port_name
            .rsplit(|c: char| !c.is_ascii_digit())
            .next()
            .and_then(|n| n.parse::<u64>().ok())
            .unwrap_or_default();
        // In the sd2psx composite descriptor, the second CDC interface starts at 3.
        let candidate = (usb.interface == Some(3), number, port.port_name);
        let best = adapters.entry(serial).or_insert_with(|| candidate.clone());
        if candidate > *best {
            *best = candidate;
        }
    }
    Ok(adapters.into_values().map(|(_, _, name)| name).collect())
}

pub fn validate_exe(data: &[u8]) -> Result<()> {
    ensure!(
        (4096..=EXE_MAX).contains(&data.len()) && data.len().is_multiple_of(2048),
        "Choose a PS-X EXE with a 2 KiB header and sector-aligned program data"
    );
    ensure!(
        data.starts_with(b"PS-X EXE"),
        "The file has no PS-X EXE header"
    );
    ensure!(
        u32_at(data, 0x1c) as usize == data.len() - 2048,
        "The program size in the PS-X EXE header does not match the file"
    );
    Ok(())
}

pub fn send(port: &str, data: &[u8]) -> Result<()> {
    validate_exe(data)?;
    ensure!(
        ports()?.iter().any(|name| name == port),
        "That DevLink adapter is no longer available. Refresh adapters and try again."
    );
    let mut stream = serialport::new(port, 115_200)
        .timeout(Duration::from_millis(100))
        .dtr_on_open(false)
        .open()
        .with_context(|| format!("Could not open DevLink data port {port}"))?;
    std::thread::sleep(Duration::from_millis(150));
    stream.clear(ClearBuffer::Input)?;
    stream.write_data_terminal_ready(true)?;
    let result = Connection::new(&mut *stream).deploy(data);
    if result.is_ok() {
        // Give the adapter time to acknowledge the receipt to the PS1.
        std::thread::sleep(Duration::from_millis(250));
    }
    result
}

fn u32_at(data: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(data[at..at + 4].try_into().unwrap())
}

fn encode_record(kind: u8, payload: &[u8]) -> Vec<u8> {
    let mut raw = vec![kind];
    raw.extend_from_slice(&(payload.len() as u16).to_le_bytes());
    raw.extend_from_slice(payload);
    raw.extend_from_slice(&crc32fast::hash(&raw).to_le_bytes());
    let mut wire = Vec::with_capacity(raw.len() + 2);
    // The full unencoded record is at most 242 bytes, below COBS's run limit.
    for run in raw.split(|b| *b == 0) {
        wire.push((run.len() + 1) as u8);
        wire.extend_from_slice(run);
    }
    wire.push(0);
    wire
}

fn decode_record(mut wire: &[u8]) -> Option<(u8, Vec<u8>)> {
    let mut raw = Vec::with_capacity(wire.len());
    while let Some((&run, rest)) = wire.split_first() {
        let end = usize::from(run.checked_sub(1)?);
        raw.extend_from_slice(rest.get(..end)?);
        wire = &rest[end..];
        if !wire.is_empty() {
            raw.push(0);
        }
    }
    let body_end = raw.len().checked_sub(4)?;
    if body_end < 3
        || crc32fast::hash(&raw[..body_end]) != u32_at(&raw, body_end)
        || usize::from(u16::from_le_bytes([raw[1], raw[2]])) != body_end - 3
    {
        return None;
    }
    Some((raw[0], raw[3..body_end].to_vec()))
}

#[derive(Default)]
struct Decoder {
    wire: Vec<u8>,
    discarding: bool,
    records: VecDeque<(u8, Vec<u8>)>,
}

impl Decoder {
    fn feed(&mut self, data: &[u8]) {
        for &byte in data {
            if byte == 0 {
                if !self.discarding {
                    self.records.extend(decode_record(&self.wire));
                }
                self.wire.clear();
                self.discarding = false;
            } else if self.wire.len() == RECORD_MAX - 1 {
                self.discarding = true;
            } else {
                self.wire.push(byte);
            }
        }
    }
}

struct Connection<'a> {
    port: &'a mut dyn SerialPort,
    decoder: Decoder,
    session: Option<u32>,
    packet_max: usize,
    request_id: u32,
}

impl<'a> Connection<'a> {
    fn new(port: &'a mut dyn SerialPort) -> Self {
        Self {
            port,
            decoder: Decoder::default(),
            session: None,
            packet_max: 0,
            request_id: rand::random(),
        }
    }

    fn read(&mut self, limit: usize) -> io::Result<()> {
        let mut bytes = [0; 4096];
        let count = self.port.read(&mut bytes[..limit])?;
        if count == 0 {
            return Err(io::Error::new(
                ErrorKind::UnexpectedEof,
                "DevLink data port closed",
            ));
        }
        self.decoder.feed(&bytes[..count]);
        Ok(())
    }

    fn next_record(&mut self) -> Result<Option<Vec<u8>>> {
        while let Some((kind, body)) = self.decoder.records.pop_front() {
            match kind {
                1 if self.session.is_some()
                    && (PACKET_HEADER..=PACKET_MAX).contains(&body.len()) =>
                {
                    return Ok(Some(body));
                }
                2 if body.len() == 7 && body[0] <= 1 => {
                    let session = u32_at(&body, 1);
                    let up = body[0] == 1 && session != 0;
                    if let Some(current) = self.session {
                        ensure!(
                            up && session == current,
                            "DevLink console disconnected during the transfer"
                        );
                    }
                    if up {
                        self.session = Some(session);
                        self.packet_max =
                            usize::from(u16::from_le_bytes([body[5], body[6]])).min(PACKET_MAX);
                    }
                }
                _ => {}
            }
        }
        Ok(None)
    }

    fn wait_link(&mut self) -> Result<()> {
        let deadline = Instant::now() + REPLY_TIMEOUT;
        while self.session.is_none() {
            ensure!(
                Instant::now() < deadline,
                "DevLink console is not connected. Start the PS1 DevLink loader."
            );
            self.read_until_ready()?;
            self.next_record()?;
        }
        Ok(())
    }

    fn read_until_ready(&mut self) -> Result<()> {
        match self.read(4096) {
            Ok(()) => Ok(()),
            Err(error)
                if matches!(
                    error.kind(),
                    ErrorKind::TimedOut | ErrorKind::Interrupted | ErrorKind::WouldBlock
                ) =>
            {
                Ok(())
            }
            Err(error) => Err(error).context("Could not read the DevLink data port"),
        }
    }

    fn check_link(&mut self) -> Result<()> {
        // Drain events and detect a link transition without blocking on idle input.
        while self.next_record()?.is_some() {}
        let available = (self.port.bytes_to_read()? as usize).min(4096);
        if available > 0 {
            self.read(available)
                .context("Could not read the DevLink data port")?;
            while self.next_record()?.is_some() {}
        }
        Ok(())
    }

    fn transmit(&mut self, packet: &[u8]) -> Result<()> {
        self.check_link()?;
        ensure!(
            packet.len() <= self.packet_max,
            "DevLink console receive limit is too small"
        );
        let wire = encode_record(1, packet);
        let deadline = Instant::now() + REPLY_TIMEOUT;
        let mut left = wire.as_slice();
        while !left.is_empty() {
            ensure!(
                Instant::now() < deadline,
                "Writing to the DevLink data port timed out"
            );
            match self.port.write(left) {
                Ok(0) => std::thread::sleep(Duration::from_millis(1)),
                Ok(count) => left = &left[count..],
                Err(error)
                    if matches!(
                        error.kind(),
                        ErrorKind::Interrupted | ErrorKind::TimedOut | ErrorKind::WouldBlock
                    ) => {}
                Err(error) => {
                    return Err(error).context("Could not write to the DevLink data port")
                }
            }
        }
        Ok(())
    }

    fn request(
        &mut self,
        command: u16,
        run: u32,
        body: &[u8],
        timeout: Duration,
    ) -> Result<Vec<u8>> {
        self.request_id = self.request_id.wrapping_add(1).max(1);
        let outgoing = packet(command, 0, self.request_id, run, body);
        self.transmit(&outgoing)?;
        let deadline = Instant::now() + timeout;
        loop {
            while let Some(response) = self.next_record()? {
                if response[..2] == outgoing[..2]
                    && response[2] == 1
                    && response[4..12] == outgoing[4..12]
                {
                    let status = response[3];
                    if status != 0 {
                        let description = match status {
                            1 => "command unsupported",
                            2 => "invalid or incomplete EXE",
                            3 => "loader busy",
                            4 => "loader in the wrong state",
                            5 => "checksum mismatch",
                            _ => "unknown error",
                        };
                        bail!("The console rejected command 0x{command:04x}: {description}");
                    }
                    return Ok(response[PACKET_HEADER..].to_vec());
                }
            }
            ensure!(
                Instant::now() < deadline,
                "The console did not acknowledge command 0x{command:04x}"
            );
            self.read_until_ready()?;
        }
    }

    fn probe(&mut self) -> Result<()> {
        let challenge = rand::random::<[u8; 8]>();
        ensure!(
            self.request(PING, 0, &challenge, REPLY_TIMEOUT)? == challenge,
            "The DevLink console did not answer the connection check"
        );
        Ok(())
    }

    fn deploy(&mut self, exe: &[u8]) -> Result<()> {
        self.wait_link()?;
        self.probe()?;
        let run = rand::random::<u32>().max(1);
        let mut begin = vec![1]; // PS-X EXE
        begin.extend_from_slice(&(exe.len() as u32).to_le_bytes());
        begin.extend_from_slice(&crc32fast::hash(exe).to_le_bytes());
        self.request(BEGIN, run, &begin, REPLY_TIMEOUT)
            .context("Could not start the EXE upload")?;

        let deadline = Instant::now() + UPLOAD_TIMEOUT;
        let step = self.packet_max - PACKET_HEADER - 4;
        for (index, chunk) in exe.chunks(step).enumerate() {
            ensure!(
                Instant::now() < deadline,
                "EXE upload timed out. Restart the PS1 loader before retrying."
            );
            let mut body = ((index * step) as u32).to_le_bytes().to_vec();
            body.extend_from_slice(chunk);
            self.transmit(&packet(DATA, 2, 0, run, &body))?;
        }
        self.request(END, run, &[], Duration::from_secs(30))
            .context("Could not verify the uploaded EXE")?;
        self.probe()?;
        self.request(EXECUTE, run, &[], REPLY_TIMEOUT)
            .context("Launch acknowledgement failed. Check the console before retrying.")?;
        Ok(())
    }
}

fn packet(command: u16, kind: u8, request: u32, run: u32, body: &[u8]) -> Vec<u8> {
    let mut data = Vec::with_capacity(PACKET_HEADER + body.len());
    data.extend_from_slice(&command.to_le_bytes());
    data.extend_from_slice(&[kind, 0]);
    data.extend_from_slice(&request.to_le_bytes());
    data.extend_from_slice(&run.to_le_bytes());
    data.extend_from_slice(body);
    data
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn usb_wire_matches_reference_and_resynchronizes() {
        let data = [0x44, 0x4c, 0xff, 0];
        let wire = [3, 1, 4, 4, 0x44, 0x4c, 0xff, 5, 0x60, 0xd0, 0x58, 0x5e, 0];
        assert_eq!(encode_record(1, &data), wire);
        let mut decoder = Decoder::default();
        decoder.feed(&[1; RECORD_MAX + 10]);
        decoder.feed(&[0]);
        for byte in wire {
            decoder.feed(&[byte]);
        }
        assert_eq!(decoder.records.pop_front(), Some((1, data.to_vec())));
        assert!(decoder.records.is_empty());
    }

    #[cfg(unix)]
    fn exercise_upload(disconnect: bool) -> Result<()> {
        use std::io::{Read, Write};

        let mut exe = vec![0; 4096];
        exe[..8].copy_from_slice(b"PS-X EXE");
        exe[0x1c..0x20].copy_from_slice(&2048u32.to_le_bytes());
        validate_exe(&exe)?;
        let (mut console, mut host) = serialport::TTYPort::pair()?;
        console.set_timeout(REPLY_TIMEOUT)?;
        host.set_timeout(Duration::from_millis(100))?;
        let expected = exe.clone();
        let peer = std::thread::spawn(move || {
            let up = [1, 0x78, 0x56, 0x34, 0x12, 0xeb, 0];
            console.write_all(&encode_record(2, &up)).unwrap();
            let mut decoder = Decoder::default();
            let mut input = [0; 1024];
            let mut received = Vec::new();
            let mut run = 0;
            let mut probed = false;
            let mut verified = false;
            loop {
                let read = console.read(&mut input).unwrap();
                decoder.feed(&input[..read]);
                while let Some((kind, message)) = decoder.records.pop_front() {
                    assert_eq!(kind, 1);
                    let command = u16::from_le_bytes([message[0], message[1]]);
                    let body = &message[PACKET_HEADER..];
                    let request = u32_at(&message, 4);
                    let run_id = u32_at(&message, 8);
                    let mut response = Vec::new();
                    match command {
                        PING => {
                            assert_eq!(body.len(), 8);
                            response.extend_from_slice(body);
                            probed = true;
                        }
                        BEGIN => {
                            assert!(probed && run_id != 0);
                            assert_eq!(body[0], 1);
                            assert_eq!(u32_at(body, 1) as usize, expected.len());
                            assert_eq!(u32_at(body, 5), crc32fast::hash(&expected));
                            run = run_id;
                            probed = false;
                        }
                        DATA => {
                            assert_eq!(message[2], 2);
                            assert_eq!(run_id, run);
                            assert_eq!(u32_at(body, 0) as usize, received.len());
                            received.extend_from_slice(&body[4..]);
                            continue;
                        }
                        END => {
                            assert_eq!(run_id, run);
                            assert_eq!(received, expected);
                            verified = true;
                        }
                        EXECUTE => {
                            assert!(!disconnect && verified && probed);
                            assert_eq!(run_id, run);
                            assert!(body.is_empty());
                        }
                        _ => panic!("Unexpected command {command:04x}"),
                    }
                    let mut wire =
                        encode_record(1, &packet(command, 1, request, run_id, &response));
                    if disconnect && command == END {
                        wire.extend(encode_record(2, &[0, 0, 0, 0, 0, 0xeb, 0]));
                    }
                    console.write_all(&wire).unwrap();
                    if command == EXECUTE || disconnect && command == END {
                        return console;
                    }
                }
            }
        });
        let result = Connection::new(&mut host).deploy(&exe);
        let _console = peer.join().unwrap();
        if disconnect {
            assert!(format!("{:#}", result.unwrap_err()).contains("disconnected"));
        } else {
            result?;
        }
        Ok(())
    }

    #[cfg(unix)]
    #[test]
    fn upload_verifies_and_executes_one_run() -> Result<()> {
        exercise_upload(false)
    }

    #[cfg(unix)]
    #[test]
    fn upload_cannot_execute_across_a_link_change() -> Result<()> {
        exercise_upload(true)
    }
}
