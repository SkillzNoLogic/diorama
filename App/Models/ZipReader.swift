import Foundation
import zlib

/// Reads .zip archives: central directory (with ZIP64), stored and deflated entries, CRC
/// check. Decompression is the system zlib; nothing here is third-party code. Extraction
/// streams through 64 KB buffers, so archive and file sizes don't matter for memory.
///
/// Not supported, reported as errors: encryption, multi-disk archives, methods other than
/// stored (0) and deflate (8).
final class ZipReader {
    struct Entry {
        /// Path inside the archive with `/` separators, as stored (not yet made safe:
        /// see `safeComponents`).
        var name: String
        var isDirectory: Bool
        var isSymlink: Bool
        var method: UInt16
        var flags: UInt16
        var crc32: UInt32
        var compressedSize: UInt64
        var uncompressedSize: UInt64
        var localHeaderOffset: UInt64

        /// The entry's path as components that are safe to create under a destination
        /// folder: no absolute paths, no drive letters, no `.`/`..`, every component valid
        /// for Windows. nil if the entry must not be extracted.
        var safeComponents: [String]? {
            var parts: [String] = []
            for raw in name.split(separator: "/", omittingEmptySubsequences: true) {
                if raw == "." { continue }
                if raw == ".." { return nil }
                // "C:" as a first component: an absolute Windows path.
                if parts.isEmpty, raw.count == 2, raw.last == ":" { return nil }
                parts.append(WindowsPath.sanitize(component: String(raw), fallback: "_"))
            }
            return parts.isEmpty ? nil : parts
        }
    }

    enum ZipError: LocalizedError, Equatable {
        case cannotOpen(String)
        case notZip
        case truncated
        case multiDisk
        case encrypted(String)
        case unsupportedMethod(String, UInt16)
        case corrupt(String)
        case crcMismatch(String)
        case write(String)
        case cancelled

        var errorDescription: String? {
            switch self {
            case .cannotOpen(let why): "Can't open the archive: \(why)"
            case .notZip: "Not a zip archive."
            case .truncated: "The zip archive is incomplete (cut off)."
            case .multiDisk: "Multi-part zip archives aren't supported."
            case .encrypted(let name): "The archive is password-protected (\(name))."
            case .unsupportedMethod(let name, let m): "\(name) uses a compression method that isn't supported (\(m))."
            case .corrupt(let what): "The zip archive is damaged: \(what)"
            case .crcMismatch(let name): "The zip archive is damaged: \(name) fails its checksum."
            case .write(let why): "Couldn't write a file: \(why)"
            case .cancelled: "Cancelled."
            }
        }
    }

    private(set) var entries: [Entry] = []
    private let fd: Int32
    private let fileSize: UInt64

    /// Sum of the uncompressed sizes of all file entries.
    var totalUncompressedSize: UInt64 { entries.reduce(0) { $0 &+ ($1.isDirectory ? 0 : $1.uncompressedSize) } }

    init(url: URL) throws {
        fd = open(url.path, O_RDONLY | O_CLOEXEC)
        guard fd >= 0 else { throw ZipError.cannotOpen(String(cString: strerror(errno))) }
        var st = stat()
        guard fstat(fd, &st) == 0, st.st_size >= 0 else {
            close(fd)
            throw ZipError.cannotOpen(String(cString: strerror(errno)))
        }
        fileSize = UInt64(st.st_size)
        do { try readCentralDirectory() } catch { close(fd); throw error }
    }

    deinit { close(fd) }

    /// True if the file starts like a zip (local header, or the empty-archive record).
    static func looksLikeZip(_ url: URL) -> Bool {
        guard let h = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? h.close() }
        guard let d = try? h.read(upToCount: 4), d.count == 4 else { return false }
        return d[d.startIndex] == 0x50 && d[d.startIndex + 1] == 0x4B
            && ((d[d.startIndex + 2] == 3 && d[d.startIndex + 3] == 4) || (d[d.startIndex + 2] == 5 && d[d.startIndex + 3] == 6))
    }

    // MARK: reading

    private func read(at offset: UInt64, count: Int) throws -> [UInt8] {
        guard count >= 0, offset <= fileSize, UInt64(count) <= fileSize - offset else { throw ZipError.truncated }
        var buffer = [UInt8](repeating: 0, count: count)
        var done = 0
        while done < count {
            let n = buffer.withUnsafeMutableBytes { pread(fd, $0.baseAddress! + done, count - done, off_t(offset) + off_t(done)) }
            if n < 0 { if errno == EINTR { continue }; throw ZipError.cannotOpen(String(cString: strerror(errno))) }
            if n == 0 { throw ZipError.truncated }
            done += n
        }
        return buffer
    }

    private static func u16(_ b: [UInt8], _ o: Int) -> UInt16 { UInt16(b[o]) | UInt16(b[o + 1]) << 8 }
    private static func u32(_ b: [UInt8], _ o: Int) -> UInt32 { UInt32(u16(b, o)) | UInt32(u16(b, o + 2)) << 16 }
    private static func u64(_ b: [UInt8], _ o: Int) -> UInt64 { UInt64(u32(b, o)) | UInt64(u32(b, o + 4)) << 32 }

    private func readCentralDirectory() throws {
        // End of central directory record: 22 bytes + a comment of up to 65535 bytes.
        guard fileSize >= 22 else { throw ZipError.notZip }
        let tailLength = Int(min(fileSize, 22 + 65535))
        let tailOffset = fileSize - UInt64(tailLength)
        let tail = try read(at: tailOffset, count: tailLength)
        var eocd = -1
        var i = tailLength - 22
        while i >= 0 {
            if tail[i] == 0x50, tail[i + 1] == 0x4B, tail[i + 2] == 5, tail[i + 3] == 6,
               i + 22 + Int(Self.u16(tail, i + 20)) <= tailLength {
                eocd = i
                break
            }
            i -= 1
        }
        guard eocd >= 0 else { throw ZipError.notZip }

        var diskNumber = UInt32(Self.u16(tail, eocd + 4))
        var cdDisk = UInt32(Self.u16(tail, eocd + 6))
        var count = UInt64(Self.u16(tail, eocd + 10))
        var cdSize = UInt64(Self.u32(tail, eocd + 12))
        var cdOffset = UInt64(Self.u32(tail, eocd + 16))

        // ZIP64: a locator sits right before the EOCD when any field above overflowed.
        let eocdOffset = tailOffset + UInt64(eocd)
        if count == 0xFFFF || cdSize == 0xFFFF_FFFF || cdOffset == 0xFFFF_FFFF, eocdOffset >= 20 {
            let locator = try read(at: eocdOffset - 20, count: 20)
            if Self.u32(locator, 0) == 0x0706_4B50 {
                let recordOffset = Self.u64(locator, 8)
                let record = try read(at: recordOffset, count: 56)
                guard Self.u32(record, 0) == 0x0606_4B50 else { throw ZipError.corrupt("bad ZIP64 directory record") }
                diskNumber = Self.u32(record, 16)
                cdDisk = Self.u32(record, 20)
                count = Self.u64(record, 32)
                cdSize = Self.u64(record, 40)
                cdOffset = Self.u64(record, 48)
            }
        }
        guard diskNumber == 0, cdDisk == 0 else { throw ZipError.multiDisk }
        guard cdOffset <= fileSize, cdSize <= fileSize - cdOffset else { throw ZipError.truncated }
        guard cdSize <= 256 << 20, count <= 1_000_000 else { throw ZipError.corrupt("implausible directory size") }

        let cd = try read(at: cdOffset, count: Int(cdSize))
        var p = 0
        var result: [Entry] = []
        result.reserveCapacity(Int(count))
        for _ in 0..<count {
            guard p + 46 <= cd.count, Self.u32(cd, p) == 0x0201_4B50 else { throw ZipError.corrupt("bad directory entry") }
            let madeBy = Self.u16(cd, p + 4)
            let flags = Self.u16(cd, p + 8)
            let method = Self.u16(cd, p + 10)
            let crc = Self.u32(cd, p + 16)
            var compressed = UInt64(Self.u32(cd, p + 20))
            var uncompressed = UInt64(Self.u32(cd, p + 24))
            let nameLength = Int(Self.u16(cd, p + 28))
            let extraLength = Int(Self.u16(cd, p + 30))
            let commentLength = Int(Self.u16(cd, p + 32))
            let startDisk = Self.u16(cd, p + 34)
            let externalAttributes = Self.u32(cd, p + 38)
            var localOffset = UInt64(Self.u32(cd, p + 42))
            let nameStart = p + 46
            let extraStart = nameStart + nameLength
            guard extraStart + extraLength + commentLength <= cd.count else { throw ZipError.corrupt("directory entry runs past the end") }

            // ZIP64 extended information: only the fields that overflowed, in this order.
            var e = extraStart
            while e + 4 <= extraStart + extraLength {
                let id = Self.u16(cd, e), size = Int(Self.u16(cd, e + 2))
                guard e + 4 + size <= extraStart + extraLength else { break }
                if id == 0x0001 {
                    var q = e + 4
                    let end = e + 4 + size
                    if uncompressed == 0xFFFF_FFFF, q + 8 <= end { uncompressed = Self.u64(cd, q); q += 8 }
                    if compressed == 0xFFFF_FFFF, q + 8 <= end { compressed = Self.u64(cd, q); q += 8 }
                    if localOffset == 0xFFFF_FFFF, q + 8 <= end { localOffset = Self.u64(cd, q); q += 8 }
                }
                e += 4 + size
            }
            guard startDisk == 0 || startDisk == 0xFFFF else { throw ZipError.multiDisk }

            let nameBytes = Array(cd[nameStart..<extraStart])
            let name = Self.decodeName(nameBytes, utf8Flag: flags & 0x0800 != 0)
                .replacingOccurrences(of: "\\", with: "/")
            // Unix mode in the high 16 bits when the archive was made on Unix (host 3).
            let unixMode = (madeBy >> 8) == 3 ? (externalAttributes >> 16) : 0
            let isSymlink = unixMode & 0o170000 == 0o120000
            let isDirectory = name.hasSuffix("/") || unixMode & 0o170000 == 0o040000
                || (externalAttributes & 0x10 != 0 && uncompressed == 0 && (madeBy >> 8) != 3)
            result.append(Entry(name: name, isDirectory: isDirectory, isSymlink: isSymlink, method: method,
                                flags: flags, crc32: crc, compressedSize: compressed,
                                uncompressedSize: uncompressed, localHeaderOffset: localOffset))
            p = extraStart + extraLength + commentLength
        }
        entries = result
    }

    /// Names are UTF-8 when flag bit 11 says so, and usually also when it doesn't (macOS,
    /// Linux, 7-Zip). Anything that isn't valid UTF-8 is read as code page 437, the format's
    /// default.
    private static func decodeName(_ bytes: [UInt8], utf8Flag: Bool) -> String {
        if let s = String(bytes: bytes, encoding: .utf8) { return s }
        let cp437 = String.Encoding(rawValue: CFStringConvertEncodingToNSStringEncoding(
            CFStringEncoding(CFStringEncodings.dosLatinUS.rawValue)))
        return String(bytes: bytes, encoding: cp437) ?? String(decoding: bytes, as: UTF8.self)
    }

    // MARK: extracting

    /// Writes one file entry to `destination` (parent folder must exist; an existing file
    /// is replaced). `wrote` is called with the number of bytes written since its last call;
    /// `isCancelled` is polled between chunks. On any error the partial file is removed.
    func extract(_ entry: Entry, to destination: URL, wrote: (Int) -> Void = { _ in },
                 isCancelled: () -> Bool = { false }) throws {
        guard !entry.isDirectory else { return }
        guard entry.flags & 0x0001 == 0 else { throw ZipError.encrypted(entry.name) }
        guard entry.method == 0 || entry.method == 8 else { throw ZipError.unsupportedMethod(entry.name, entry.method) }

        let header = try read(at: entry.localHeaderOffset, count: 30)
        guard Self.u32(header, 0) == 0x0403_4B50 else { throw ZipError.corrupt("bad header for \(entry.name)") }
        let dataOffset = entry.localHeaderOffset + 30 + UInt64(Self.u16(header, 26)) + UInt64(Self.u16(header, 28))
        guard dataOffset <= fileSize, entry.compressedSize <= fileSize - dataOffset else { throw ZipError.truncated }

        let out = open(destination.path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0o644)
        guard out >= 0 else { throw ZipError.write("\(destination.lastPathComponent): \(String(cString: strerror(errno)))") }
        var ok = false
        defer {
            close(out)
            if !ok { unlink(destination.path) }
        }

        func writeAll(_ p: UnsafeRawPointer, _ n: Int) throws {
            var done = 0
            while done < n {
                let w = write(out, p + done, n - done)
                if w < 0 { if errno == EINTR { continue }; throw ZipError.write("\(destination.lastPathComponent): \(String(cString: strerror(errno)))") }
                done += w
            }
            wrote(n)
        }

        let chunk = 64 * 1024
        var input = [UInt8](repeating: 0, count: chunk)
        var remaining = entry.compressedSize
        var position = dataOffset
        var crc = crc32(0, nil, 0)
        var total: UInt64 = 0

        func fill() throws -> Int {
            let n = Int(min(UInt64(chunk), remaining))
            guard n > 0 else { return 0 }
            var done = 0
            while done < n {
                let r = input.withUnsafeMutableBytes { pread(fd, $0.baseAddress! + done, n - done, off_t(position) + off_t(done)) }
                if r < 0 { if errno == EINTR { continue }; throw ZipError.cannotOpen(String(cString: strerror(errno))) }
                if r == 0 { throw ZipError.truncated }
                done += r
            }
            position += UInt64(n)
            remaining -= UInt64(n)
            return n
        }

        if entry.compressedSize == 0 && entry.uncompressedSize == 0 {
            // An empty file, whatever method the archiver wrote down.
        } else if entry.method == 0 {
            guard entry.compressedSize == entry.uncompressedSize else { throw ZipError.corrupt("sizes of \(entry.name) disagree") }
            while true {
                if isCancelled() { throw ZipError.cancelled }
                let n = try fill()
                if n == 0 { break }
                try input.withUnsafeBytes { raw in
                    crc = crc32(crc, raw.bindMemory(to: Bytef.self).baseAddress, uInt(n))
                    try writeAll(raw.baseAddress!, n)
                }
                total += UInt64(n)
            }
        } else {
            var stream = z_stream()
            // Raw deflate (no zlib header): negative window bits.
            guard inflateInit2_(&stream, -MAX_WBITS, ZLIB_VERSION, Int32(MemoryLayout<z_stream>.size)) == Z_OK else {
                throw ZipError.corrupt("can't start decompression")
            }
            defer { inflateEnd(&stream) }
            var output = [UInt8](repeating: 0, count: chunk)
            var finished = false
            while !finished {
                if isCancelled() { throw ZipError.cancelled }
                let n = try fill()
                if n == 0 { throw ZipError.corrupt("\(entry.name) ends early") }
                try input.withUnsafeMutableBytes { inRaw in
                    stream.next_in = inRaw.bindMemory(to: Bytef.self).baseAddress
                    stream.avail_in = uInt(n)
                    // Keep calling while there is input, or while the last call filled the
                    // output buffer (more may be waiting inside zlib).
                    var outputWasFull = false
                    while (stream.avail_in > 0 || outputWasFull) && !finished {
                        try output.withUnsafeMutableBytes { outRaw in
                            stream.next_out = outRaw.bindMemory(to: Bytef.self).baseAddress
                            stream.avail_out = uInt(chunk)
                            let rc = inflate(&stream, Z_NO_FLUSH)
                            // Z_BUF_ERROR with no input left only means "nothing more for now".
                            guard rc == Z_OK || rc == Z_STREAM_END || (rc == Z_BUF_ERROR && stream.avail_in == 0) else {
                                throw ZipError.corrupt("\(entry.name) doesn't decompress")
                            }
                            let produced = chunk - Int(stream.avail_out)
                            outputWasFull = stream.avail_out == 0
                            total += UInt64(produced)
                            // A declared size that the data exceeds: stop before the disk fills.
                            guard total <= entry.uncompressedSize else { throw ZipError.corrupt("\(entry.name) is larger than the archive says") }
                            if produced > 0 {
                                crc = crc32(crc, outRaw.bindMemory(to: Bytef.self).baseAddress, uInt(produced))
                                try writeAll(outRaw.baseAddress!, produced)
                            }
                            if rc == Z_STREAM_END { finished = true }
                        }
                    }
                }
            }
        }
        guard total == entry.uncompressedSize else { throw ZipError.corrupt("\(entry.name) has the wrong size") }
        guard UInt32(truncatingIfNeeded: crc) == entry.crc32 else { throw ZipError.crcMismatch(entry.name) }
        ok = true
    }
}
