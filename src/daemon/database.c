#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "database.h"

static void ensure_column(sqlite3 *db, const char *sql)
{
	char *err = NULL;
	sqlite3_exec(db, sql, NULL, NULL, &err);
	if (err)
		sqlite3_free(err);
}

sqlite3 *database_open(const char *filename)
{
	sqlite3 *db = NULL;

	if (sqlite3_open(filename, &db) != SQLITE_OK)
	{
		fprintf(stderr, "Database error: %s\n", sqlite3_errmsg(db));
		return NULL;
	}
	sqlite3_busy_timeout(db, 1000);
	sqlite3_exec(db, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
	sqlite3_exec(db, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
	return db;
}

int create_table(sqlite3 *db)
{
	const char *sql =
		"CREATE TABLE IF NOT EXISTS clipboard ("
		"id INTEGER PRIMARY KEY AUTOINCREMENT,"
		"content TEXT NOT NULL,"
		"pinned INTEGER NOT NULL DEFAULT 0,"
		"favorite INTEGER NOT NULL DEFAULT 0,"
		"created_at DATETIME DEFAULT CURRENT_TIMESTAMP"
		");";
	char *error_message = NULL;
	int result = sqlite3_exec(db, sql, NULL, NULL, &error_message);

	if (result != SQLITE_OK)
	{
		fprintf(stderr, "Table creation failed: %s\n", error_message);
		sqlite3_free(error_message);
		return 1;
	}

	ensure_column(db, "ALTER TABLE clipboard ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0;");
	ensure_column(db, "ALTER TABLE clipboard ADD COLUMN favorite INTEGER NOT NULL DEFAULT 0;");
	ensure_column(db, "ALTER TABLE clipboard ADD COLUMN kind TEXT NOT NULL DEFAULT 'text';");
	ensure_column(db, "ALTER TABLE clipboard ADD COLUMN mime TEXT NOT NULL DEFAULT '';");
	ensure_column(db, "ALTER TABLE clipboard ADD COLUMN image BLOB;");
	sqlite3_exec(db, "CREATE INDEX IF NOT EXISTS idx_clipboard_content ON clipboard(content);", NULL, NULL, NULL);
	return 0;
}

static int delete_by_id(sqlite3 *db, int id)
{
	sqlite3_stmt *stmt = NULL;
	int rc;
	if (sqlite3_prepare_v2(db, "DELETE FROM clipboard WHERE id=?;", -1, &stmt, NULL) != SQLITE_OK)
		return 1;
	sqlite3_bind_int(stmt, 1, id);
	rc = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	return (rc == SQLITE_DONE) ? 0 : 1;
}

static int get_latest(sqlite3 *db, int *id, char *kind, int kind_size)
{
	const char *sql = "SELECT id, kind FROM clipboard ORDER BY id DESC LIMIT 1;";
	sqlite3_stmt *stmt = NULL;
	int ok = 0;
	if (id) *id = -1;
	if (kind && kind_size > 0) kind[0] = '\0';
	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		return 0;
	if (sqlite3_step(stmt) == SQLITE_ROW)
	{
		if (id) *id = sqlite3_column_int(stmt, 0);
		if (kind && kind_size > 0 && sqlite3_column_text(stmt, 1))
			snprintf(kind, kind_size, "%s", (const char *)sqlite3_column_text(stmt, 1));
		ok = 1;
	}
	sqlite3_finalize(stmt);
	return ok;
}

int insert_clipboard(sqlite3 *db, const char *text)
{
	const char *pin_sql = "SELECT MAX(pinned) FROM clipboard WHERE kind='text' AND content = ?;";
	const char *del_sql = "DELETE FROM clipboard WHERE kind='text' AND content = ?;";
	const char *insert_sql = "INSERT INTO clipboard(content, pinned, kind, mime, image) VALUES(?, ?, 'text', '', NULL);";
	sqlite3_stmt *stmt = NULL;
	int result;
	int pinned = 0;
	int latest_id = -1;
	char latest_kind[16] = {0};

	if (!text || text[0] == '\0')
		return 0;

	/* Skip no-op duplicate of the most recent entry */
	if (get_latest(db, &latest_id, latest_kind, (int)sizeof(latest_kind)) && latest_id >= 0 &&
		strcmp(latest_kind, "text") == 0)
	{
		char latest[8192] = {0};
		if (get_clipboard_text(db, latest_id, latest, (int)sizeof(latest)) == 0 && strcmp(latest, text) == 0)
			return 0;
	}

	if (sqlite3_prepare_v2(db, pin_sql, -1, &stmt, NULL) == SQLITE_OK)
	{
		sqlite3_bind_text(stmt, 1, text, -1, SQLITE_TRANSIENT);
		if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) != SQLITE_NULL)
			pinned = sqlite3_column_int(stmt, 0);
	}
	sqlite3_finalize(stmt);

	if (sqlite3_prepare_v2(db, del_sql, -1, &stmt, NULL) == SQLITE_OK)
	{
		sqlite3_bind_text(stmt, 1, text, -1, SQLITE_TRANSIENT);
		sqlite3_step(stmt);
	}
	sqlite3_finalize(stmt);

	if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) != SQLITE_OK)
	{
		fprintf(stderr, "Prepare failed: %s\n", sqlite3_errmsg(db));
		return 1;
	}
	sqlite3_bind_text(stmt, 1, text, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt, 2, pinned ? 1 : 0);
	result = sqlite3_step(stmt);
	if (result != SQLITE_DONE)
		fprintf(stderr, "Insert failed: %s\n", sqlite3_errmsg(db));
	sqlite3_finalize(stmt);
	return (result == SQLITE_DONE) ? 0 : 1;
}

int insert_clipboard_image(sqlite3 *db, const unsigned char *data, int size, const char *mime)
{
	const char *pin_sql = "SELECT MAX(pinned) FROM clipboard WHERE kind='image' AND length(image)=? AND image=?;";
	const char *del_sql = "DELETE FROM clipboard WHERE kind='image' AND length(image)=? AND image=?;";
	const char *insert_sql =
		"INSERT INTO clipboard(content, pinned, kind, mime, image) VALUES(?, ?, 'image', ?, ?);";
	sqlite3_stmt *stmt = NULL;
	char label[128];
	int result;
	int pinned = 0;
	int latest_id = -1;
	char latest_kind[16] = {0};

	if (!data || size <= 0)
		return 1;
	if (!mime || !mime[0]) mime = "image/png";
	snprintf(label, sizeof(label), "[image %s %d bytes]", mime, size);

	if (get_latest(db, &latest_id, latest_kind, (int)sizeof(latest_kind)) && latest_id >= 0 &&
		strcmp(latest_kind, "image") == 0)
	{
		unsigned char *latest_data = NULL;
		int latest_size = 0;
		char latest_mime[128] = {0};
		if (get_clipboard_image(db, latest_id, &latest_data, &latest_size, latest_mime, (int)sizeof(latest_mime)) == 0 &&
			latest_data && latest_size == size && memcmp(latest_data, data, (size_t)size) == 0)
		{
			free(latest_data);
			return 0;
		}
		free(latest_data);
	}

	if (sqlite3_prepare_v2(db, pin_sql, -1, &stmt, NULL) == SQLITE_OK)
	{
		sqlite3_bind_int(stmt, 1, size);
		sqlite3_bind_blob(stmt, 2, data, size, SQLITE_TRANSIENT);
		if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) != SQLITE_NULL)
			pinned = sqlite3_column_int(stmt, 0);
	}
	sqlite3_finalize(stmt);

	if (sqlite3_prepare_v2(db, del_sql, -1, &stmt, NULL) == SQLITE_OK)
	{
		sqlite3_bind_int(stmt, 1, size);
		sqlite3_bind_blob(stmt, 2, data, size, SQLITE_TRANSIENT);
		sqlite3_step(stmt);
	}
	sqlite3_finalize(stmt);

	if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) != SQLITE_OK)
		return 1;
	sqlite3_bind_text(stmt, 1, label, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt, 2, pinned ? 1 : 0);
	sqlite3_bind_text(stmt, 3, mime, -1, SQLITE_TRANSIENT);
	sqlite3_bind_blob(stmt, 4, data, size, SQLITE_TRANSIENT);
	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	return (result == SQLITE_DONE) ? 0 : 1;
}

void database_close(sqlite3 *db)
{
	if (db)
		sqlite3_close(db);
}

int get_clipboard(sqlite3 *db, char *buffer, int size)
{
	const char *sql = "SELECT content FROM clipboard WHERE kind='text' ORDER BY pinned DESC, id DESC LIMIT 1;";
	sqlite3_stmt *stmt = NULL;

	if (!buffer || size <= 0)
		return 1;
	buffer[0] = '\0';

	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		return 1;

	if (sqlite3_step(stmt) == SQLITE_ROW)
	{
		const unsigned char *text = sqlite3_column_text(stmt, 0);
		snprintf(buffer, size, "%s", text ? (const char *)text : "");
	}

	sqlite3_finalize(stmt);
	return 0;
}

int get_clipboard_id(sqlite3 *db, char *buffer, int size)
{
	const char *sql = "SELECT id FROM clipboard WHERE kind='text' ORDER BY pinned DESC, id DESC LIMIT 1;";
	sqlite3_stmt *stmt = NULL;

	if (!buffer || size <= 0)
		return 1;
	buffer[0] = '\0';

	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		return 1;

	if (sqlite3_step(stmt) == SQLITE_ROW)
		snprintf(buffer, size, "%d", sqlite3_column_int(stmt, 0));

	sqlite3_finalize(stmt);
	return 0;
}

static void append_json_escaped(char *out, int out_size, int *pos, const char *s)
{
	int i;

	if (*pos >= out_size - 1)
		return;
	out[(*pos)++] = '"';
	for (i = 0; s && s[i] && *pos < out_size - 2; i++)
	{
		unsigned char c = (unsigned char)s[i];
		if (c == '"' || c == '\\')
		{
			if (*pos >= out_size - 2) break;
			out[(*pos)++] = '\\';
			out[(*pos)++] = (char)c;
		}
		else if (c == '\n')
		{
			if (*pos >= out_size - 2) break;
			out[(*pos)++] = '\\';
			out[(*pos)++] = 'n';
		}
		else if (c == '\r')
		{
			if (*pos >= out_size - 2) break;
			out[(*pos)++] = '\\';
			out[(*pos)++] = 'r';
		}
		else if (c == '\t')
		{
			if (*pos >= out_size - 2) break;
			out[(*pos)++] = '\\';
			out[(*pos)++] = 't';
		}
		else if (c < 0x20)
		{
		}
		else
		{
			out[(*pos)++] = (char)c;
		}
	}
	if (*pos < out_size - 1)
		out[(*pos)++] = '"';
	out[*pos] = '\0';
}

int get_clipboard_list(sqlite3 *db, char *buffer, int size, int limit)
{
	const char *sql =
		"SELECT id, content, pinned, created_at, kind, mime, length(image) "
		"FROM clipboard ORDER BY pinned DESC, id DESC LIMIT ?;";
	sqlite3_stmt *stmt = NULL;
	int pos = 0;
	int first = 1;

	if (!buffer || size <= 2)
		return 1;
	if (limit <= 0)
		limit = 10;

	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		return 1;

	sqlite3_bind_int(stmt, 1, limit);
	buffer[pos++] = '[';
	buffer[pos] = '\0';

	while (sqlite3_step(stmt) == SQLITE_ROW)
	{
		int id = sqlite3_column_int(stmt, 0);
		const char *content = (const char *)sqlite3_column_text(stmt, 1);
		int pinned = sqlite3_column_int(stmt, 2);
		const char *created_at = (const char *)sqlite3_column_text(stmt, 3);
		const char *kind = (const char *)sqlite3_column_text(stmt, 4);
		const char *mime = (const char *)sqlite3_column_text(stmt, 5);
		int image_size = sqlite3_column_int(stmt, 6);
		int n;

		if (!first && pos < size - 2) buffer[pos++] = ',';
		first = 0;

		n = snprintf(buffer + pos, (size_t)(size - pos),
			"{\"id\":%d,\"pinned\":%d,\"image_size\":%d,\"created_at\":",
			id, pinned, image_size);
		if (n < 0) break;
		pos += n;
		if (pos >= size - 2) { pos = size - 2; break; }
		append_json_escaped(buffer, size, &pos, created_at ? created_at : "");
		n = snprintf(buffer + pos, (size_t)(size - pos), ",\"kind\":");
		if (n < 0) break;
		pos += n; if (pos >= size - 2) { pos = size - 2; break; }
		append_json_escaped(buffer, size, &pos, kind ? kind : "text");
		n = snprintf(buffer + pos, (size_t)(size - pos), ",\"mime\":");
		if (n < 0) break;
		pos += n; if (pos >= size - 2) { pos = size - 2; break; }
		append_json_escaped(buffer, size, &pos, mime ? mime : "");
		n = snprintf(buffer + pos, (size_t)(size - pos), ",\"content\":");
		if (n < 0) break;
		pos += n; if (pos >= size - 2) { pos = size - 2; break; }
		append_json_escaped(buffer, size, &pos, content ? content : "");
		if (pos < size - 2) buffer[pos++] = '}';
		buffer[pos] = '\0';
		if (pos >= size - 64)
			break;
	}

	if (pos < size - 1) buffer[pos++] = ']';
	buffer[pos] = '\0';
	sqlite3_finalize(stmt);
	return 0;
}

int get_clipboard_text(sqlite3 *db, int id, char *buffer, int size)
{
	const char *sql = "SELECT content FROM clipboard WHERE id=? AND kind='text';";
	sqlite3_stmt *stmt = NULL;
	if (!buffer || size <= 0) return 1;
	buffer[0] = '\0';
	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return 1;
	sqlite3_bind_int(stmt, 1, id);
	if (sqlite3_step(stmt) == SQLITE_ROW)
	{
		const unsigned char *text = sqlite3_column_text(stmt, 0);
		snprintf(buffer, size, "%s", text ? (const char *)text : "");
	}
	sqlite3_finalize(stmt);
	return 0;
}

int get_clipboard_image(sqlite3 *db, int id, unsigned char **data, int *size, char *mime, int mime_size)
{
	const char *sql = "SELECT image, length(image), mime FROM clipboard WHERE id=? AND kind='image';";
	sqlite3_stmt *stmt = NULL;
	const void *blob;
	int blob_size;
	const unsigned char *m;
	if (!data || !size) return 1;
	*data = NULL; *size = 0;
	if (mime && mime_size > 0) mime[0] = '\0';
	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return 1;
	sqlite3_bind_int(stmt, 1, id);
	if (sqlite3_step(stmt) == SQLITE_ROW)
	{
		blob = sqlite3_column_blob(stmt, 0);
		blob_size = sqlite3_column_int(stmt, 1);
		m = sqlite3_column_text(stmt, 2);
		if (blob && blob_size > 0)
		{
			*data = (unsigned char *)malloc((size_t)blob_size);
			if (*data)
			{
				memcpy(*data, blob, (size_t)blob_size);
				*size = blob_size;
				if (mime && mime_size > 0)
					snprintf(mime, mime_size, "%s", m ? (const char *)m : "image/png");
			}
		}
	}
	sqlite3_finalize(stmt);
	return (*data && *size > 0) ? 0 : 1;
}

int set_clipboard_pinned(sqlite3 *db, int id, int pinned)
{
	sqlite3_stmt *stmt = NULL;
	int rc;

	if (sqlite3_prepare_v2(db, "UPDATE clipboard SET pinned=? WHERE id=?;", -1, &stmt, NULL) != SQLITE_OK)
		return 1;
	sqlite3_bind_int(stmt, 1, pinned ? 1 : 0);
	sqlite3_bind_int(stmt, 2, id);
	rc = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	return (rc == SQLITE_DONE) ? 0 : 1;
}

int promote_clipboard(sqlite3 *db, int id)
{
	const char *sql =
		"INSERT INTO clipboard(content, pinned, favorite, kind, mime, image, created_at) "
		"SELECT content, pinned, favorite, kind, mime, image, CURRENT_TIMESTAMP FROM clipboard WHERE id=?;";
	sqlite3_stmt *stmt = NULL;
	int rc;
	int latest_id = -1;
	char latest_kind[16] = {0};

	if (id <= 0) return 1;
	if (get_latest(db, &latest_id, latest_kind, (int)sizeof(latest_kind)) && latest_id == id)
		return 0;

	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		return 1;
	sqlite3_bind_int(stmt, 1, id);
	rc = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	if (rc != SQLITE_DONE)
		return 1;
	return delete_by_id(db, id);
}

int delete_clipboard(sqlite3 *db, int id)
{
	return delete_by_id(db, id);
}

void prune_clipboard(sqlite3 *db, int limit)
{
	sqlite3_stmt *stmt = NULL;
	const char *sql =
		"DELETE FROM clipboard WHERE pinned=0 AND id NOT IN ("
		"SELECT id FROM clipboard WHERE pinned=0 ORDER BY id DESC LIMIT ?"
		");";
	if (limit < 0) return;
	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		return;
	sqlite3_bind_int(stmt, 1, limit);
	sqlite3_step(stmt);
	sqlite3_finalize(stmt);
}
