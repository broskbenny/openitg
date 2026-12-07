/* Browser content and state backend for the original RageFileManager.
 * Read only the manifest at mount time. File reads request bounded ranges;
 * writes target the separate server-side state overlay, never original data.
 */
#include "global.h"
#include "RageFile.h"
#include "RageFileDriver.h"
#include "RageUtil.h"
#include "RageUtil_FileDB.h"
#include "RageThreads.h"
#include <emscripten.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits.h>

namespace {
const int RANGE_BYTES = 256 * 1024;
const int MAX_STATE_BYTES = 32 * 1024 * 1024;

// Transfer a length-checked NUL-delimited manifest into Wasm memory.
// No asset bytes are read here. JSON is parsed by the browser.
EM_JS(int, BrowserManifestSize, (), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('GET', '/api/manifest', false);
		xhr.send(null);
		if (xhr.status !== 200) return -1;
		const rows = JSON.parse(xhr.responseText);
		const fields = [];
		for (const row of rows) {
			if (!Array.isArray(row) || (row[0] !== 'content' && row[0] !== 'state') ||
			    typeof row[1] !== 'string' || row[1].includes(String.fromCharCode(0))) continue;
			if (row[2] !== null && (!Number.isSafeInteger(row[2]) || row[2] < 0 || row[2] > 2147483647)) continue;
			const parts = row[1].split('/');
			if (parts.some(p => !p || p === '.' || p === '..' || p.includes(String.fromCharCode(92)))) continue;
			fields.push(row[0], row[1], String(row[2] === null ? -1 : row[2]),
			            String(Math.trunc(Number(row[3]) || 0) % 2147483647));
		}
		const bytes = new TextEncoder().encode(fields.length ? fields.join(String.fromCharCode(0)) + String.fromCharCode(0) : '');
		globalThis.openitgManifestBytes = bytes;
		return bytes.length;
	} catch (e) {
		console.error('OpenITG manifest request failed', e);
		return -1;
	}
});

EM_JS(int, BrowserManifestRead, (char *dest, int length), {
	const bytes = globalThis.openitgManifestBytes;
	if (!bytes || bytes.length !== length) return -1;
	HEAPU8.set(bytes, dest);
	delete globalThis.openitgManifestBytes;
	return length;
});

EM_JS(int, BrowserReadRange, (const char *path, int state, int offset, int count, int size, void *dest), {
	try {
		const url = (state ? '/state' : '/content') + UTF8ToString(path).split('/').map(encodeURIComponent).join('/');
		const xhr = new XMLHttpRequest();
		xhr.open('GET', url, false);
		xhr.setRequestHeader('Range', 'bytes=' + offset + '-' + (offset + count - 1));
		// Workers can use binary synchronous XHR. Main-thread XHR requires
		// the byte-preserving legacy text encoding for synchronous reads.
		const worker = typeof Window === 'undefined';
		if (worker) xhr.responseType = 'arraybuffer';
		else xhr.overrideMimeType('text/plain; charset=x-user-defined');
		xhr.send(null);
		if (xhr.status !== 206 ||
		    xhr.getResponseHeader('Content-Range') !== 'bytes ' + offset + '-' + (offset + count - 1) + '/' + size)
			return -1;
		if (worker) {
			const bytes = new Uint8Array(xhr.response);
			if (bytes.length !== count) return -1;
			HEAPU8.set(bytes, dest);
		} else {
			let data = xhr.responseText;
			// XHR's text decoder can override x-user-defined when the
			// bytes begin with a Unicode BOM, stripping or corrupting
			// binary data. Retry as ASCII base64 in that case.
			if (data.length !== count) {
				const retry = new XMLHttpRequest();
				retry.open('GET', url + '?encoding=base64', false);
				retry.setRequestHeader('Range', 'bytes=' + offset + '-' + (offset + count - 1));
				retry.send(null);
				if (retry.status !== 200 ||
				    retry.getResponseHeader('X-OpenITG-Content-Range') !== 'bytes ' + offset + '-' + (offset + count - 1) + '/' + size)
					return -1;
				data = atob(retry.responseText);
				if (data.length !== count) return -1;
			}
			for (let i = 0; i < count; ++i) HEAPU8[dest + i] = data.charCodeAt(i) & 255;
		}
		return count;
	} catch (e) {
		console.error('OpenITG range read failed', e);
		return -1;
	}
});

EM_JS(int, BrowserPutState, (const char *path, const void *data, int count), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('PUT', '/state' + UTF8ToString(path).split('/').map(encodeURIComponent).join('/'), false);
		xhr.setRequestHeader('Content-Type', 'application/octet-stream');
		xhr.send(HEAPU8.slice(data, data + count));
		return xhr.status === 204 ? 1 : 0;
	} catch (e) { console.error('OpenITG state write failed', e); return 0; }
});

EM_JS(int, BrowserDeleteState, (const char *path), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('DELETE', '/state' + UTF8ToString(path).split('/').map(encodeURIComponent).join('/'), false);
		xhr.send(null);
		return xhr.status === 204 ? 1 : 0;
	} catch (e) { return 0; }
});

EM_JS(int, BrowserMoveState, (const char *oldPath, const char *newPath), {
	try {
		const xhr = new XMLHttpRequest();
		xhr.open('POST', '/api/move', false);
		xhr.setRequestHeader('Content-Type', 'application/json');
		xhr.send(JSON.stringify({from: UTF8ToString(oldPath).slice(1), to: UTF8ToString(newPath).slice(1)}));
		return xhr.status === 204 ? 1 : 0;
	} catch (e) { return 0; }
});

CString Key(CString path)
{
	while (path.size() > 1 && path[path.size()-1] == '/') path.erase(path.size()-1);
	if (path.empty()) path = "/";
	path.MakeLower();
	return path;
}

struct Entry
{
	CString path;
	int size, hash;
	bool state;
	Entry(): size(-1), hash(0), state(false) {}
	Entry(const CString &p, int s, int h, bool st): path(p), size(s), hash(h), state(st) {}
};

typedef map<CString, Entry> Children;
typedef map<CString, Children> DirectoryIndex;

void AddEntry(DirectoryIndex &index, Entry entry)
{
	while (entry.path != "/" && !entry.path.empty()) {
		const CString parent = Dirname(entry.path);
		Children &children = index[Key(parent)];
		const CString name = Key(Basename(entry.path));
		if (children.find(name) == children.end() || entry.size >= 0)
			children[name] = entry;
		entry.path = parent;
		while (entry.path.size() > 1 && entry.path[entry.path.size()-1] == '/')
			entry.path.erase(entry.path.size()-1);
		entry.size = -1;
		entry.hash = 0;
	}
}

bool Lookup(const DirectoryIndex &index, const CString &path, Entry &out)
{
	DirectoryIndex::const_iterator dir = index.find(Key(Dirname(path)));
	if (dir == index.end()) return false;
	Children::const_iterator file = dir->second.find(Key(Basename(path)));
	if (file == dir->second.end()) return false;
	out = file->second;
	return true;
}

class BrowserFilenameDB : public FilenameDB
{
	DirectoryIndex m_content, m_state;
	RageMutex m_metadata, m_mutation;

	void Merge(FileSet &fs, const DirectoryIndex &index, const CString &dir)
	{
		DirectoryIndex::const_iterator it = index.find(Key(dir));
		if (it == index.end()) return;
		for (Children::const_iterator c = it->second.begin(); c != it->second.end(); ++c) {
			const Entry &e = c->second;
			File f(Basename(e.path));
			f.dir = e.size < 0;
			f.size = e.size;
			f.hash = e.hash;
			fs.files.erase(f);
			fs.files.insert(f);
		}
	}

protected:
	void PopulateFileSet(FileSet &fs, const CString &dir)
	{
		LockMut(m_metadata);
		Merge(fs, m_content, dir);
		Merge(fs, m_state, dir);
	}

public:
	BrowserFilenameDB(): m_metadata("Browser metadata"), m_mutation("Browser state writes") {}

	bool Reload()
	{
		const int len = BrowserManifestSize();
		if (len < 0) return false;
		vector<char> buffer(size_t(len) + 1, '\0');
		if (BrowserManifestRead(&buffer[0], len) != len) return false;
		const char *p = &buffer[0], *end = p + len;
		DirectoryIndex content, state;
		while (p < end) {
			const char *fields[4];
			for (int i = 0; i < 4; ++i) {
				if (p >= end) return false;
				fields[i] = p;
				const char *zero = static_cast<const char *>(memchr(p, 0, end-p));
				if (!zero) return false;
				p = zero + 1;
			}
			const bool st = strcmp(fields[0], "state") == 0;
			Entry e(CString("/") + fields[1], atoi(fields[2]), atoi(fields[3]), st);
			AddEntry(st ? state : content, e);
		}
		{
			LockMut(m_metadata);
			m_content.swap(content);
			m_state.swap(state);
		}
		FlushDirCache();
		return true;
	}

	bool Find(const CString &path, Entry &entry)
	{
		LockMut(m_metadata);
		return Lookup(m_state, path, entry) || Lookup(m_content, path, entry);
	}

	CString CanonicalPath(const CString &path)
	{
		vector<CString> parts;
		split(path, "/", parts, true);
		CString result;
		for (unsigned i = 0; i < parts.size(); ++i) {
			result += "/" + parts[i];
			Entry e;
			if (Find(result, e)) result = e.path;
		}
		return result.empty() ? CString("/") : result;
	}

	bool Save(const CString &path, const vector<unsigned char> &data)
	{
		LockMut(m_mutation);
		if (!BrowserPutState(path, data.empty() ? NULL : &data[0], data.size())) return false;
		{
			LockMut(m_metadata);
			AddEntry(m_state, Entry(path, data.size(), int(time(NULL)), true));
		}
		FlushDirCache();
		return true;
	}

	bool RemoveState(const CString &path)
	{
		LockMut(m_mutation);
		Entry e;
		{
			LockMut(m_metadata);
			if (!Lookup(m_state, path, e)) return false;
		}
		if (!BrowserDeleteState(e.path)) return false;
		{
			LockMut(m_metadata);
			m_state[Key(Dirname(e.path))].erase(Key(Basename(e.path)));
			if (e.size < 0) m_state.erase(Key(e.path));
		}
		FlushDirCache();
		return true;
	}

	bool MoveState(const CString &oldPath, const CString &newPath)
	{
		LockMut(m_mutation);
		Entry e;
		{
			LockMut(m_metadata);
			if (!Lookup(m_state, oldPath, e)) return false;
		}
		if (!BrowserMoveState(e.path, CanonicalPath(newPath))) return false;
		if (!Reload()) {
			fprintf(stderr, "OpenITG: state moved but manifest reload failed\n");
			return false;
		}
		return true;
	}
};

class HTTPReadFile : public RageFileObj
{
	Entry m_entry;
	int m_pos, m_blockStart;
	vector<unsigned char> m_block;

public:
	explicit HTTPReadFile(const Entry &e): m_entry(e), m_pos(0), m_blockStart(-1) {}
	int GetFileSize() const { return m_entry.size; }
	CString GetDisplayPath() const { return m_entry.path; }
	RageFileBasic *Copy() const { return new HTTPReadFile(*this); }

protected:
	int SeekInternal(int pos) { m_pos = clamp(pos, 0, m_entry.size); return m_pos; }

	int ReadInternal(void *dest, size_t count)
	{
		// RageFileObj may return immediately after one ReadInternal call.
		// Fill the whole requested span unless we reach actual EOF.
		const size_t wanted = min(count, size_t(m_entry.size - m_pos));
		size_t done = 0;
		while (done < wanted) {
			const int start = (m_pos / RANGE_BYTES) * RANGE_BYTES;
			if (start != m_blockStart) {
				const int length = min(RANGE_BYTES, m_entry.size - start);
				m_block.resize(length);
				if (BrowserReadRange(m_entry.path, m_entry.state, start, length, m_entry.size, &m_block[0]) != length) {
					m_blockStart = -1;
					SetError("HTTP range read failed or file changed");
					return -1;
				}
				m_blockStart = start;
			}
			const int offset = m_pos - m_blockStart;
			const size_t length = min(wanted - done, m_block.size() - size_t(offset));
			memcpy(static_cast<unsigned char *>(dest) + done, &m_block[offset], length);
			m_pos += length;
			done += length;
		}
		return done;
	}

	int WriteInternal(const void *, size_t) { SetError("Read-only file handle"); return -1; }
};

class HTTPWriteFile : public RageFileObj
{
	BrowserFilenameDB *m_db;
	CString m_path;
	vector<unsigned char> m_bytes;
	int m_pos;
	bool m_dirty, m_failed, m_log;

	int Commit()
	{
		if (m_failed) return -1;
		if (!m_dirty) return 0;
		if (!m_db->Save(m_path, m_bytes)) {
			SetError("Server state write failed");
			return -1;
		}
		m_dirty = false;
		return 0;
	}

public:
	HTTPWriteFile(BrowserFilenameDB *db, const CString &path, int mode):
		m_db(db), m_path(path), m_pos(0), m_dirty(true), m_failed(false),
		m_log((mode & RageFile::STREAMED) &&
		      (Key(path) == "/log.txt" || Key(path) == "/info.txt")) {}

	~HTTPWriteFile()
	{
		if (Commit() < 0) fprintf(stderr, "OpenITG: could not save %s\n", m_path.c_str());
	}

	int GetFileSize() const { return m_bytes.size(); }
	CString GetDisplayPath() const { return m_path; }

protected:
	int SeekInternal(int pos) { m_pos = clamp(pos, 0, GetFileSize()); return m_pos; }
	int ReadInternal(void *, size_t) { SetError("Write-only file handle"); return -1; }
	int WriteInternal(const void *src, size_t count)
	{
		if (count > size_t(MAX_STATE_BYTES - m_pos)) {
			m_failed = true;
			SetError("State file exceeds the 32 MiB server limit");
			return -1;
		}
		if (size_t(m_pos) + count > m_bytes.size()) m_bytes.resize(size_t(m_pos) + count);
		if (count) memcpy(&m_bytes[m_pos], src, count);
		m_pos += count;
		m_dirty = true;
		return count;
	}
	// Avoid synchronous network writes for every trace line. Save logs on close.
	int FlushInternal() { return m_log ? 0 : Commit(); }
};
} // namespace

class RageFileDriverHTTP : public RageFileDriver
{
	BrowserFilenameDB *DB() { return static_cast<BrowserFilenameDB *>(FDB); }
public:
	explicit RageFileDriverHTTP(const CString &root): RageFileDriver(new BrowserFilenameDB)
	{
		if (!DB()->Reload()) {
			fprintf(stderr, "OpenITG: cannot load content manifest; launch the loopback server first.\n");
			exit(1);
		}
	}

	RageFileBasic *Open(const CString &path, int mode, int &err)
	{
		Entry e;
		const bool exists = DB()->Find(path, e);
		if (exists && e.size < 0) { err = EISDIR; return NULL; }
		if (mode & RageFile::WRITE) {
			err = 0;
			return new HTTPWriteFile(DB(), DB()->CanonicalPath(path), mode);
		}
		if (!exists) { err = ENOENT; return NULL; }
		err = 0;
		return new HTTPReadFile(e);
	}

	bool Remove(const CString &path) { return DB()->RemoveState(path); }
	bool Move(const CString &oldPath, const CString &newPath) { return DB()->MoveState(oldPath, newPath); }
};
REGISTER_FILE_DRIVER(HTTP, "http");
