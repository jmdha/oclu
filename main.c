#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <dirent.h>
#include <curl/curl.h>
#include <cjson/cJSON.h>
#include <errno.h>

#define URL "http://localhost:8001"

struct curl_slist *auth_headers(const char *token) {
	char auth[1024];
	snprintf(auth, sizeof(auth), "Authorization: Bearer %s", token);
	struct curl_slist *headers = curl_slist_append(NULL, auth);
	return curl_slist_append(headers, "Content-Type: application/json");
}

int send_line(const char *token, const char *filename, unsigned int line, const char *content) {
	CURL *curl = curl_easy_init();
	if (!curl)
		return 1;

	struct curl_slist *headers = auth_headers(token);

	cJSON *body = cJSON_CreateObject();
	cJSON_AddStringToObject(body, "name", filename);
	cJSON_AddNumberToObject(body, "line", line);
	cJSON_AddStringToObject(body, "content", content);
	char *json = cJSON_PrintUnformatted(body);
	cJSON_Delete(body);

	curl_easy_setopt(curl, CURLOPT_URL, URL);
	curl_easy_setopt(curl, CURLOPT_POST, 1L);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json);

	CURLcode res = curl_easy_perform(curl);
	long status = 0;
	if (res == CURLE_OK)
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	if (status != 200)
		fprintf(stderr, "%s:%u not accepted (%s, http %ld)\n", filename, line, curl_easy_strerror(res), status);

	free(json);
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return status != 200;
}

struct resp {
	char data[65536];
	size_t len;
};

size_t collect(char *ptr, size_t size, size_t nmemb, void *ud) {
	struct resp *r = ud;
	size_t n = size * nmemb;
	if (r->len + n > sizeof(r->data))
		return 0;
	memcpy(r->data + r->len, ptr, n);
	r->len += n;
	return n;
}

long fetch_line(const char *token, const char *name) {
	CURL *curl = curl_easy_init();
	if (!curl)
		return -1;

	struct resp r = {0};
	struct curl_slist *headers = auth_headers(token);

	curl_easy_setopt(curl, CURLOPT_URL, URL);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &r);

	CURLcode res = curl_easy_perform(curl);

	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);

	if (res != CURLE_OK) {
		fprintf(stderr, "curl: %s\n", curl_easy_strerror(res));
		return -1;
	}

	long sent = 0;
	cJSON *list = cJSON_ParseWithLength(r.data, r.len);
	cJSON *entry;
	cJSON_ArrayForEach(entry, list) {
		cJSON *n = cJSON_GetObjectItem(entry, "name");
		cJSON *line = cJSON_GetObjectItem(entry, "line");
		if (cJSON_IsString(n) && cJSON_IsNumber(line) && strcmp(n->valuestring, name) == 0)
			sent = (long)line->valuedouble;
	}
	cJSON_Delete(list);
	return sent;
}

void ship_from(const char *dir, const char *token, const char *name, unsigned int sent) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "r");
	if (!f)
		return;

	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	unsigned int lineno = 0;
	while ((n = getline(&line, &cap, f)) > 0) {
		if (line[n - 1] != '\n')
			break;
		lineno++;
		if (lineno <= sent)
			continue;
		line[n - 1] = 0;
		while (send_line(token, name, lineno, line))
			sleep(1);
	}
	free(line);
	fclose(f);
	if (lineno < sent)
		ship_from(dir, token, name, 0);
}

void ship_new_lines(const char *dir, const char *token, const char *name) {
	long sent = fetch_line(token, name);
	if (sent >= 0)
		ship_from(dir, token, name, (unsigned int)sent);
}

int main(int argc, char** argv) {
	if (argc < 3) {
		fprintf(stderr, "usage: %s <directory> <api_key>\n", argv[0]);
		return 1;
	}

	char buf_notify[8192];

	int fd = inotify_init();
	if (fd < 0) {
		perror("inotify_init");
		return 1;
	}

	int wd = inotify_add_watch(fd, argv[1], IN_CREATE | IN_MODIFY);
	if (wd < 0) {
		perror("inotify_add_watch");
		close(fd);
		return 1;
	}

	DIR *d = opendir(argv[1]);
	struct dirent *de;
	while (d && (de = readdir(d)))
		if (de->d_type == DT_REG)
			ship_new_lines(argv[1], argv[2], de->d_name);
	if (d)
		closedir(d);

	while (1) {
		ssize_t len = read(fd, buf_notify, sizeof(buf_notify));
		if (len < 0) {
			if (errno == EINTR)
				continue;
			perror("read");
			break;
		}

		size_t i = 0;
		while (i < (size_t)len) {
			struct inotify_event *e = (struct inotify_event *)&buf_notify[i];

			if (e->len > 0 && !(e->mask & IN_ISDIR))
				ship_new_lines(argv[1], argv[2], e->name);

			i += sizeof(struct inotify_event) + e->len;
		}
	}

	inotify_rm_watch(fd, wd);
	close(fd);
}
