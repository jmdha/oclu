#include <sys/inotify.h>
#include <curl/curl.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>

typedef struct {
	char*  buf;
	size_t size;
} response;

static size_t cb(char* data, size_t size, size_t nmemb, void* clientp) {
	response* resp;
	char*     ptr;

	resp = (response*) clientp;
	ptr = realloc(resp->buf, resp->size + nmemb + 1);
	if (!ptr)
		return 0;

	resp->buf = ptr;
	memcpy(&(resp->buf[resp->size]), data, nmemb);
	resp->size += nmemb;
	resp->buf[resp->size] = 0;

	return nmemb;
}

int fetch(size_t* offset, char* id, const char* buf) {
	CURL*    curl;
	CURLcode result;
	long     status;
	response resp = { 0 };

	curl = curl_easy_init();
	if (!curl)
		return 1;

	curl_easy_setopt(curl, CURLOPT_URL, "http://localhost:8080/progress");
	curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
	curl_easy_setopt(curl, CURLOPT_POST, 1L);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, buf);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void*)&resp);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "oclu/1.0 (Linux)");

	result = curl_easy_perform(curl);
	if (result != CURLE_OK) {
		free(resp.buf);
		curl_easy_cleanup(curl);
		return 1;
	}

	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup(curl);

	if (status < 200 || status >= 300)
		return 1;

	if (sscanf(resp.buf, "%zu %63s", offset, id) != 2) {
		free(resp.buf);
		return 1;
	}

	free(resp.buf);
	return 0;
}

int send_chunk(size_t offset, const char* id, const char* buf) {
	CURL*    curl;
	CURLcode result;
	long     status;
	char     hbuf[1024];
	struct   curl_slist* headers = NULL;

	curl = curl_easy_init();
	if (!curl)
		return 1;

	snprintf(hbuf, sizeof(hbuf), "Id: %s", id);
	headers = curl_slist_append(headers, hbuf);
	snprintf(hbuf, sizeof(hbuf), "Offset: %zu", offset);
	headers = curl_slist_append(headers, hbuf);

	curl_easy_setopt(curl, CURLOPT_URL, "http://localhost:8080/upload");
	curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
	curl_easy_setopt(curl, CURLOPT_POST, 1L);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, buf);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "oclu/1.0 (Linux)");

	result = curl_easy_perform(curl);
	if (result != CURLE_OK) {
		curl_easy_cleanup(curl);
		return 1;
	}

	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup(curl);

	if (status < 200 || status >= 300)
		return 1;

	return 0;
}

int handle(const char* path) {
	size_t offset;
	size_t len;
	char   id[32];
	char   buf[8192];
	FILE*  file;

	file = fopen(path, "r");
	if (!file)
		return 1;

	if (fread(buf, 1, sizeof(buf) - 1, file) != sizeof(buf) - 1) {
		fclose(file);
		return 1;
	}
	buf[sizeof(buf) - 1] = '\0';

	if (fetch(&offset, id, buf) != 0) {
		fclose(file);
		return 1;
	}

	if (fseek(file, offset, SEEK_SET) != 0) {
		fclose(file);
		return 1;
	}

	while ((len = fread(buf, 1, sizeof(buf) - 1, file)) > 0) {
		buf[len] = '\0';
		if (send_chunk(offset, id, buf) != 0)
			break;
		offset += sizeof(buf) - 1;
	}

	fclose(file);
	return 0;
}

int scan(const char* path) {
	DIR*           dir;
	struct dirent* entry;
	char           buf[1024];

	dir = opendir(path);
	if (dir == NULL) {
		perror("opendir");
		return 1;
	}

	while ((entry = readdir(dir)) != NULL) {
		if (entry->d_type != DT_REG)
			continue;
		snprintf(buf, sizeof(buf), "%s/%s", path, entry->d_name);
		if (handle(buf) != 0) {
			closedir(dir);
			return 1;
		}
	}

	closedir(dir);
	return 0;
}

int main(int argc, char* argv[]) {
	int                   fd;
	int                   wd;
	ssize_t               len;
	char*                 ptr;
	char                  buf[8192];
	char                  path[1024];
	struct inotify_event* e;

	if (argc < 2) {
		printf("usage: %s <dir>\n", argv[0]);
		return 0;
	}

	curl_global_init(CURL_GLOBAL_DEFAULT);

	fd = inotify_init();
	if (fd == -1) {
		perror("inotify_init");
		return 0;
	}

	wd = inotify_add_watch(fd, argv[1], IN_MODIFY);
	if (wd == -1) {
		close(fd);
		perror("inotify_add_watch");
		return 0;
	}

	if (scan(argv[1]) != 0) {
		inotify_rm_watch(fd, wd);
		close(fd);
		return 0;
	}

	for (;;) {
		len = read(fd, buf, sizeof(buf));
		if (len < 0) {
			perror("read");
			break;
		}

		for (ptr = buf; ptr < buf + len;) {
			e = (struct inotify_event*) ptr;
			if (e->len < 0)
				continue;

			if (e->mask & IN_ISDIR)
				continue;

			snprintf(path, sizeof(path), "%s/%s", argv[1], e->name);

			if (handle(path) != 0)
				fprintf(stderr, "failed to update %s", e->name);

			ptr += sizeof(struct inotify_event) + e->len;
		}
	}

	inotify_rm_watch(fd, wd);
	close(fd);
	return 0;
}
