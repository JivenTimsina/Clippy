#pragma once
#include <sqlite3.h>

sqlite3 *database_open(const char *filename);
int create_table(sqlite3 *db);
int insert_clipboard(sqlite3 *db, const char *text);
int insert_clipboard_image(sqlite3 *db, const unsigned char *data, int size, const char *mime);
void database_close(sqlite3 *db);
int get_clipboard(sqlite3 *db, char *buffer, int size);
int get_clipboard_id(sqlite3 *db, char *buffer, int size);
int get_clipboard_list(sqlite3 *db, char *buffer, int size, int limit);
int get_clipboard_text(sqlite3 *db, int id, char *buffer, int size);
int get_clipboard_image(sqlite3 *db, int id, unsigned char **data, int *size, char *mime, int mime_size);
int set_clipboard_pinned(sqlite3 *db, int id, int pinned);
int promote_clipboard(sqlite3 *db, int id);
int delete_clipboard(sqlite3 *db, int id);
void prune_clipboard(sqlite3 *db, int limit);
