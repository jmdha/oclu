#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <unistd.h>
#include <string.h>
#include <curl/curl.h>

const char URL[] = "localhost:8080/api/upload";

int fetch_progress(size_t* progress, const char* path, const char* apikey) {
	char *buf = NULL;
	size_t size = 0;
	FILE* stream = open_memstream(&buf, &size);
	if (!stream) {
		perror("open_memstream");
		return -1;
	}
	
	CURL* curl = curl_easy_init();
	if (!curl) {
		fprintf(stderr, "failed to init curl\n");
		fclose(stream);
		free(buf);
		return -1;
	}
	
	char hbuf[1024];
	struct curl_slist* headers = NULL;
	snprintf(hbuf, sizeof(hbuf), "Authorization: Bearer %s", apikey);
	headers = curl_slist_append(headers, hbuf);
	snprintf(hbuf, sizeof(hbuf), "Filename: %s", path);
	headers = curl_slist_append(headers, hbuf);
	
	curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
	curl_easy_setopt(curl, CURLOPT_URL, URL);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, stream);
	
	CURLcode res = curl_easy_perform(curl);
	curl_slist_free_all(headers);
	
	if (res != CURLE_OK) {
		fprintf(stderr, "curl_easy_perform %s\n", curl_easy_strerror(res));
		curl_easy_cleanup(curl);
		fclose(stream);
		free(buf);
		return -1;
	}
	long code = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
	curl_easy_cleanup(curl);
	fflush(stream);
	fclose(stream);
	
	if (code < 200 || code >= 300) {
		fprintf(stderr, "http status %ld\n", code);
		free(buf);
		return -1;
	}

	char* end;
	long val = strtol(buf, &end, 10);
	free(buf);
	if (end == buf) return -1;
	*progress = val;
	return 0;
}

int send_line(const char* filename, size_t offset, const char* content, const char* apikey) {
	CURL* curl = curl_easy_init();
	if (!curl) {
		fprintf(stderr, "failed to initialize curl\n");
		return -1;
	}

	char hbuf[1024];
	struct curl_slist* headers = NULL;
	snprintf(hbuf, sizeof(hbuf), "Authorization: Bearer %s", apikey);
	headers = curl_slist_append(headers, hbuf);
	snprintf(hbuf, sizeof(hbuf), "Filename: %s", filename);
	headers = curl_slist_append(headers, hbuf);
	snprintf(hbuf, sizeof(hbuf), "Offset: %zu", offset);
	headers = curl_slist_append(headers, hbuf);

	curl_easy_setopt(curl, CURLOPT_POST, 1L);
	curl_easy_setopt(curl, CURLOPT_URL, URL);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, content);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(content));
	curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);

	CURLcode res = curl_easy_perform(curl);
	curl_slist_free_all(headers);

	if (res != CURLE_OK) {
		fprintf(stderr, "curl_easy_perform %s\n", curl_easy_strerror(res));
		curl_easy_cleanup(curl);
		return -1;
	}

	long code = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
	curl_easy_cleanup(curl);

	if (code < 200 || code >= 300) {
		fprintf(stderr, "http status %ld\n", code);
		return -1;
	}
	return 0;
}

int send_file(const char* dir, const char* file, const char* apikey) {
	size_t progress;
	if (fetch_progress(&progress, file, apikey) != 0)
		return 1;
	printf("Progress %s %zu\n", file, progress);

	char path[512];
	snprintf(path, sizeof(path), "%s/%s", dir, file);
	FILE* fp = fopen(path, "r");
	if (fp == NULL) {
		perror("open file");
		return 1;
	}
	
	if (fseek(fp, (long)progress, SEEK_SET) != 0) {
		perror("fseek");
		fclose(fp);
		return 1;
	}

	char buf[8192];
	size_t len;
	while ((len = fread(buf, 1, sizeof(buf) - 1, fp)) > 0) {
		buf[len] = '\0';
		if (send_line(file, progress, buf, apikey) != 0) {
			printf("failed to send\n");
			fclose(fp);
			return 1;
		}
		progress += len;
	}

	fclose(fp);
	return 0;
}

int main(int argc, char* argv[]) {
	if (argc < 2) {
	    printf("usage: %s <dir> <apikey>\n", argv[0]);
	    return 1;
	}
	
	curl_global_init(CURL_GLOBAL_DEFAULT);
	
	int fd = inotify_init();
	if (fd == -1) {
	    perror("inotify_init1");
	    return 1;
	}
	
	int wd = inotify_add_watch(fd, argv[1], IN_MODIFY);
	if (wd == -1) {
	    	fprintf(stderr, "failed to watch %s\n", argv[1]);
	    	return 1;
	}
	
	char buf[8192];
	for (;;) {
		ssize_t len = read(fd, buf, sizeof(buf));
		if (len < 0) {
			perror("read");
			break;
		}

		for (char* ptr = buf; ptr < buf + len;) {
			struct inotify_event* e = (struct inotify_event*) ptr;
			if (e->len < 0)
				continue;

			if (e->mask & IN_ISDIR)
				continue;

			if (send_file(argv[1], e->name, argv[2]) != 0) {
				fprintf(stderr, "failed to send file updates %s\n", e->name);
			}
			ptr += sizeof(struct inotify_event) + e->len;
		}
	}
	
	inotify_rm_watch(fd, wd);
	close(fd);
	return 1;
}
