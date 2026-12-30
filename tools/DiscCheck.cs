// Is this dump of a Dreamcast disc whole, and is it the disc this project is made for? Reading only: nothing is written here except by Extract(), which takes the four pieces of program
// that have to be translated out of your own dump and puts them into the build folder on the same PC.
// Compiled when it is needed, by the C# compiler that is part of Windows (PowerShell's Add-Type). Written for that old compiler: C# 5.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;

public sealed class DiscTrack { public int Number; public uint Lba; public int Type; public int Size; public string Path; public long Offset; public uint Sectors; }

public sealed class DiscResult {
    public string Gdi = "", Title = "", Product = "", Version = "", Region = "", Date = "", BootSha1 = "", BootName = "";
    public int Disc, Discs;
    public bool Whole, Known;                                   // Whole: nothing missing and every sector's own checksum right. Known: the release this project was made with
    public List<string> Faults = new List<string>();            // what is wrong, in plain words
}

public static class DiscCheck {
    public const string KnownProduct = "MK-5105950", KnownVersion = "V1.001", KnownDate = "20001005";
    public const string KnownBoot = "9d7151615e45c3cb627df9f5b0e37960fdff732d";     // SHA-1 of 1ST_READ.BIN of the European disc 1
    static readonly uint[] T = Tables();
    static uint[] Tables() {
        var t = new uint[8 * 256];
        for (uint i = 0; i < 256; ++i) { uint c = i; for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? (c >> 1) ^ 0xD8018001u : c >> 1; t[i] = c; }
        for (int n = 1; n < 8; ++n) for (int i = 0; i < 256; ++i) { uint p = t[(n - 1) * 256 + i]; t[n * 256 + i] = (p >> 8) ^ t[p & 255]; }
        return t;
    }
    // the checksum that stands behind the data of every CD-ROM sector
    static uint Edc(byte[] b, int at, int n) {
        uint c = 0; uint[] t = T; int end = at + n;
        for (; at + 8 <= end; at += 8) {
            uint x = BitConverter.ToUInt32(b, at) ^ c, y = BitConverter.ToUInt32(b, at + 4);
            c = t[1792 + (x & 255)] ^ t[1536 + (x >> 8 & 255)] ^ t[1280 + (x >> 16 & 255)] ^ t[1024 + (x >> 24)]
              ^ t[768 + (y & 255)] ^ t[512 + (y >> 8 & 255)] ^ t[256 + (y >> 16 & 255)] ^ t[y >> 24];
        }
        for (; at < end; ++at) c = (c >> 8) ^ t[(c ^ b[at]) & 255];
        return c;
    }
    static byte Bcd(uint v) { return (byte)(v / 10 * 16 + v % 10); }
    static uint Le(byte[] b, int p) { return BitConverter.ToUInt32(b, p); }
    static string Txt(byte[] b, int p, int n) {
        var s = new StringBuilder();
        for (int i = 0; i < n; ++i) s.Append(b[p + i] >= 32 && b[p + i] < 127 ? (char)b[p + i] : ' ');
        return s.ToString().Trim();
    }

    // A .gdi file: the number of tracks, then a line for each: number, first sector, 4 = data or 0 = sound, bytes a sector, file name, offset.
    public static List<DiscTrack> Tracks(string gdi, List<string> faults) {
        var all = new List<DiscTrack>(); string dir = Path.GetDirectoryName(Path.GetFullPath(gdi)); int want = 0; bool first = true;
        foreach (string raw in File.ReadAllLines(gdi, Encoding.Default)) {
            string l = raw.Trim(); if (l.Length == 0) continue;
            if (first) { first = false; int.TryParse(l, out want); continue; }
            var w = new List<string>(); int i = 0;
            while (i < l.Length) {
                while (i < l.Length && char.IsWhiteSpace(l[i])) ++i; if (i >= l.Length) break;
                int e; if (l[i] == '"') { e = l.IndexOf('"', i + 1); if (e < 0) e = l.Length; w.Add(l.Substring(i + 1, e - i - 1)); i = e + 1; }
                else { e = i; while (e < l.Length && !char.IsWhiteSpace(l[e])) ++e; w.Add(l.Substring(i, e - i)); i = e; }
            }
            if (w.Count < 6) { faults.Add("the track list has a line that is not complete: " + l); continue; }
            string name = w[4]; for (int k = 5; k + 1 < w.Count; ++k) name += " " + w[k];          // a file name with blanks and without quotes
            var t = new DiscTrack();
            if (!int.TryParse(w[0], out t.Number) || !uint.TryParse(w[1], out t.Lba) || !int.TryParse(w[2], out t.Type) || !int.TryParse(w[3], out t.Size) || !long.TryParse(w[w.Count - 1], out t.Offset)) { faults.Add("the track list has a line that cannot be read: " + l); continue; }
            t.Path = Path.Combine(dir, name); all.Add(t);
        }
        if (all.Count != want || want == 0) faults.Add("the track list says " + want + " tracks and names " + all.Count);
        return all;
    }

    sealed class Reader : IDisposable {                           // data sectors by their number on the disc
        readonly List<DiscTrack> tracks; readonly Dictionary<DiscTrack, FileStream> open = new Dictionary<DiscTrack, FileStream>();
        public Reader(List<DiscTrack> t) { tracks = t; }
        public bool Sector(uint at, byte[] to) {
            foreach (DiscTrack t in tracks) {
                if (t.Type != 4 || at < t.Lba || at >= t.Lba + t.Sectors) continue;
                FileStream f; if (!open.TryGetValue(t, out f)) { f = new FileStream(t.Path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 16); open[t] = f; }
                f.Position = t.Offset + (long)(at - t.Lba) * t.Size + (t.Size == 2352 ? 16 : 0);
                int got = 0; while (got < 2048) { int n = f.Read(to, got, 2048 - got); if (n <= 0) return false; got += n; }
                return true;
            }
            return false;
        }
        public byte[] File(uint at, uint size) {
            var all = new byte[size]; var s = new byte[2048];
            for (uint q = 0; q * 2048 < size; ++q) { if (!Sector(at + q, s)) return null; Array.Copy(s, 0, all, q * 2048, Math.Min(2048, size - q * 2048)); }
            return all;
        }
        public void Dispose() { foreach (FileStream f in open.Values) f.Dispose(); }
    }

    struct Entry { public uint Lba, Size; }
    // every file of the disc: "FOLDER/NAME" and where it lies
    static Dictionary<string, Entry> Files(Reader r, List<string> faults) {
        var files = new Dictionary<string, Entry>(); var h = new byte[2048];
        if (!r.Sector(45016, h) || Txt(h, 1, 5) != "CD001") { faults.Add("there is no list of files where a Dreamcast disc has it"); return files; }
        var dirs = new Stack<KeyValuePair<string, Entry>>(); var seen = new HashSet<uint>();
        dirs.Push(new KeyValuePair<string, Entry>("", new Entry { Lba = Le(h, 158), Size = Le(h, 166) }));
        while (dirs.Count > 0) {
            KeyValuePair<string, Entry> d = dirs.Pop(); if (!seen.Add(d.Value.Lba)) continue;
            for (uint q = 0; q * 2048 < d.Value.Size; ++q) {
                if (!r.Sector(d.Value.Lba + q, h)) { faults.Add("the folder " + (d.Key == "" ? "/" : d.Key) + " of the disc lies outside the dump"); break; }
                for (int i = 0; i < 2048 && h[i] != 0 && i + h[i] <= 2048; i += h[i]) {
                    if (h[i + 32] == 1 && h[i + 33] < 2) continue;
                    string n = Txt(h, i + 33, h[i + 32]); int v = n.IndexOf(';'); if (v >= 0) n = n.Substring(0, v);
                    var e = new Entry { Lba = Le(h, i + 2), Size = Le(h, i + 10) };
                    if ((h[i + 25] & 2) != 0) dirs.Push(new KeyValuePair<string, Entry>(d.Key + n + "/", e)); else files[d.Key + n] = e;
                }
            }
        }
        return files;
    }

    static string Sha1(byte[] b) { using (var s = SHA1.Create()) return BitConverter.ToString(s.ComputeHash(b)).Replace("-", "").ToLowerInvariant(); }

    // What the disc says about itself: read from its header, in an instant.
    public static DiscResult Header(string gdi) {
        var x = new DiscResult(); x.Gdi = Path.GetFullPath(gdi); List<DiscTrack> tracks;
        try { tracks = Tracks(gdi, x.Faults); } catch (Exception e) { x.Faults.Add("the track list cannot be read: " + e.Message); return x; }
        Sizes(tracks, x.Faults); Head(tracks, x); return x;
    }
    static void Sizes(List<DiscTrack> tracks, List<string> faults) {
        foreach (DiscTrack t in tracks) {
            var f = new FileInfo(t.Path); string name = Path.GetFileName(t.Path);
            if (!f.Exists) { faults.Add("the file " + name + " (track " + t.Number + ") is missing"); continue; }
            if (t.Size != 2352) faults.Add("track " + t.Number + " is written with " + t.Size + " bytes a sector instead of 2352, so the disc's own checksums are not in it");
            if (t.Size <= 0) continue;
            long len = f.Length - t.Offset; if (len % t.Size != 0) faults.Add("the file " + name + " (track " + t.Number + ") ends in the middle of a sector");
            t.Sectors = (uint)(len / t.Size);
        }
    }
    static void Head(List<DiscTrack> tracks, DiscResult x) {
        var h = new byte[2048];
        using (var r = new Reader(tracks)) {
            if (!r.Sector(45000, h) || Txt(h, 0, 16) != "SEGA SEGAKATANA") { x.Faults.Add("this is not a dump of a Dreamcast game disc (no header at sector 45000)"); return; }
            x.Product = Txt(h, 0x40, 10); x.Version = Txt(h, 0x4A, 6); x.Date = Txt(h, 0x50, 8); x.Region = Txt(h, 0x30, 8); x.BootName = Txt(h, 0x60, 16); x.Title = Txt(h, 0x80, 128);
            string dev = Txt(h, 0x20, 16); int g = dev.IndexOf("GD-ROM", StringComparison.Ordinal);
            if (g >= 0 && g + 8 < dev.Length) { int.TryParse(dev.Substring(g + 6, 1), out x.Disc); int.TryParse(dev.Substring(g + 8, 1), out x.Discs); }
            uint c = 0xFFFF; for (int i = 0x40; i < 0x50; ++i) { c ^= (uint)h[i] << 8; for (int k = 0; k < 8; ++k) c = (c & 0x8000) != 0 ? (c << 1 ^ 4129) & 0xFFFF : c << 1 & 0xFFFF; }
            if (dev.Length < 4 || !dev.StartsWith(c.ToString("X4"), StringComparison.OrdinalIgnoreCase)) x.Faults.Add("the header's own checksum is wrong");
            var none = new List<string>(); Entry e; Dictionary<string, Entry> files = Files(r, none);
            if (files.TryGetValue(x.BootName, out e)) { byte[] b = r.File(e.Lba, e.Size); if (b != null) x.BootSha1 = Sha1(b); }
        }
        x.Known = x.Product == KnownProduct && x.Version == KnownVersion && x.Date == KnownDate && (x.Disc != 1 || x.BootSha1 == KnownBoot);
    }

    // The whole check. `say` gets the progress, 0 to 100.
    public static DiscResult Check(string gdi, Action<int> say) {
        var x = new DiscResult(); x.Gdi = Path.GetFullPath(gdi); List<DiscTrack> tracks;
        try { tracks = Tracks(gdi, x.Faults); } catch (Exception e) { x.Faults.Add("the track list cannot be read: " + e.Message); return x; }
        Sizes(tracks, x.Faults); Head(tracks, x);
        for (int i = 0; i < tracks.Count; ++i) {
            uint end = tracks[i].Lba + tracks[i].Sectors; if (tracks[i].Sectors == 0) continue;
            if (i + 1 < tracks.Count) { if (end > tracks[i + 1].Lba) x.Faults.Add("track " + tracks[i].Number + " runs into the next one"); else if (tracks[i + 1].Lba - end > 150 && tracks[i + 1].Lba != 45000) x.Faults.Add("between track " + tracks[i].Number + " and the next one " + (tracks[i + 1].Lba - end) + " sectors are missing"); }
            else if (end != 549150) x.Faults.Add("the last track ends at sector " + end + "; a GD-ROM ends at 549150");
        }
        long all = 0, done = 0; foreach (DiscTrack t in tracks) all += (long)t.Sectors * 2352; int shown = -1;
        var bad = new HashSet<uint>(); var b = new byte[2352 * 1024];
        foreach (DiscTrack t in tracks) {
            if (t.Sectors == 0 || t.Size != 2352) continue;
            long wrong = 0, order = 0; uint first = 0;
            using (var f = new FileStream(t.Path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 20, FileOptions.SequentialScan)) {
                f.Position = t.Offset;
                for (uint s = 0; s < t.Sectors;) {
                    int n = (int)Math.Min(1024, t.Sectors - s), got = 0; while (got < n * 2352) { int k = f.Read(b, got, n * 2352 - got); if (k <= 0) break; got += k; }
                    if (got != n * 2352) { x.Faults.Add("the file " + Path.GetFileName(t.Path) + " cannot be read to its end"); break; }
                    if (t.Type == 4) for (int i = 0; i < n; ++i) {
                        int p = i * 2352; uint at = t.Lba + s + (uint)i, m = at + 150;
                        bool mark = b[p] == 0 && b[p + 11] == 0; for (int q = 1; q < 11 && mark; ++q) mark = b[p + q] == 255;
                        bool number = b[p + 12] == Bcd(m / 75 / 60) && b[p + 13] == Bcd(m / 75 % 60) && b[p + 14] == Bcd(m % 75), sum = mark && Edc(b, p, 2064) == Le(b, p + 2064);
                        if (!mark || !sum) { if (wrong++ == 0) first = at; bad.Add(at); } else if (!number) { if (order++ == 0) first = at; bad.Add(at); }
                    }
                    s += (uint)n; done += (long)n * 2352; int now = all == 0 ? 100 : (int)(done * 100 / all); if (say != null && now != shown) say(shown = now);
                }
            }
            if (wrong > 0) x.Faults.Add("track " + t.Number + ": " + wrong + " sectors whose checksum is wrong, the first one is sector " + first);
            if (order > 0) x.Faults.Add("track " + t.Number + ": " + order + " sectors that do not belong where they are, the first one is sector " + first);
        }
        using (var r = new Reader(tracks)) {
            Dictionary<string, Entry> files = Files(r, x.Faults); long outside = 0, over = 0; string name = "";
            foreach (KeyValuePair<string, Entry> e in files) {
                uint n = (e.Value.Size + 2047) / 2048; if (n == 0) continue; bool inside = false, good = true;
                foreach (DiscTrack t in tracks) if (t.Type == 4 && e.Value.Lba >= t.Lba && e.Value.Lba + n <= t.Lba + t.Sectors) inside = true;
                if (!inside) { ++outside; name = e.Key; continue; }
                if (bad.Count > 0) { for (uint q = 0; q < n && good; ++q) good = !bad.Contains(e.Value.Lba + q); if (!good) { ++over; name = e.Key; } }
            }
            if (outside > 0) x.Faults.Add(outside + " files of the disc are not in the dump, for example " + name);
            if (over > 0) x.Faults.Add(over + " files of the disc are damaged, for example " + name);
            if (files.Count == 0) x.Faults.Add("the disc's list of files is empty");
        }
        x.Whole = x.Faults.Count == 0; return x;
    }

    // ---- the four pieces of program that the translator needs, out of your own dump ----
    static byte[] Gunzip(byte[] b) { using (var z = new GZipStream(new MemoryStream(b), CompressionMode.Decompress)) using (var o = new MemoryStream()) { z.CopyTo(o); return o.ToArray(); } }
    // a .PKS archive: a head of 16 bytes, then +8 how many files and +12 where their list is; 20 bytes each: name 8, extension 4, place, size
    static byte[] FromPack(byte[] pks, string part) {
        const int head = 16; if (Txt(pks, 0, 4) != "PAKS" || Txt(pks, head, 4) != "IPAC") throw new InvalidDataException("the archive of Space Harrier is not what was expected");
        uint count = Le(pks, head + 8), dir = Le(pks, head + 12); if (dir + 20 * (long)count > pks.Length - head) { uint k = count; count = dir; dir = k; }
        for (uint i = 0; i < count; ++i) {
            int e = (int)(head + dir + 20 * i); string name = (Txt(pks, e, 8) + "." + Txt(pks, e + 8, 4)).ToUpperInvariant();
            if (name.IndexOf(part, StringComparison.Ordinal) < 0) continue;
            var body = new byte[Le(pks, e + 16)]; Array.Copy(pks, head + Le(pks, e + 12), body, 0, body.Length);
            return body.Length > 2 && body[0] == 0x1F && body[1] == 0x8B ? Gunzip(body) : body;
        }
        throw new InvalidDataException("the archive of Space Harrier has no program in it");
    }
    static readonly string[,] Want = {
        { "1ST_READ.BIN", KnownBoot }, { "HANGON/HANGON.EMU", "84e10b56033975f5cf426cc10ed4524dcbbe163c" },
        { "HANGON/GAME.BIN", "64fe33271857433af9525cee92eabbd30e55a5c2" }, { "HARRIER/EMU.BIN", "f12a976f20ee6fb21c731f7060b632338f93df18" } };
    // Writes them below `to`; an error text, or null when all four are there and are the known ones.
    public static string Extract(string gdi, string to) {
        var faults = new List<string>(); List<DiscTrack> tracks = Tracks(gdi, faults); Sizes(tracks, faults);
        using (var r = new Reader(tracks)) {
            Dictionary<string, Entry> files = Files(r, faults);
            Func<string, byte[]> read = delegate(string n) { Entry e; byte[] b = files.TryGetValue(n, out e) ? r.File(e.Lba, e.Size) : null; if (b == null) throw new InvalidDataException("the disc has no file " + n + ", or it cannot be read"); return b; };
            try {
                byte[] hang = read("HANGON/HANGON.BIN"); var game = new byte[0x20000]; Array.Copy(hang, game, game.Length);
                byte[][] have = { read("1ST_READ.BIN"), read("HANGON/HANGON.EMU"), game, FromPack(read("HARRIER/HARRIER.PKS"), "EMU") };
                for (int i = 0; i < 4; ++i) {
                    if (Sha1(have[i]) != Want[i, 1]) return "the program " + Want[i, 0] + " of this disc is another version than the one this project knows";
                    string p = Path.Combine(to, Want[i, 0].Replace('/', Path.DirectorySeparatorChar)); Directory.CreateDirectory(Path.GetDirectoryName(p)); File.WriteAllBytes(p, have[i]);
                }
            } catch (Exception e) { return e.Message; }
        }
        return null;
    }
}
