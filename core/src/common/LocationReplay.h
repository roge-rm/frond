#pragma once

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline bool frondGpsSentence(const char* sentence, size_t size) {
 if (size < 5 || sentence[0] != '$' || sentence[size - 3] != '*' ||
     !isxdigit((unsigned char)sentence[size - 2]) || !isxdigit((unsigned char)sentence[size - 1]))
  return false;
 unsigned checksum = 0;
 for (size_t i = 1; i < size - 3; ++i) {
  const unsigned char byte = sentence[i];
  if (byte < 32 || byte > 126 || byte == '*') return false;
  checksum ^= byte;
 }
 const char hex[] = {sentence[size - 2], sentence[size - 1], 0};
 return checksum == strtoul(hex, NULL, 16);
}

// Blank lines separate one-second epochs. The serial wire always uses CRLF.
static inline bool frondGpsReadEpoch(FILE* gps_route, char* gps_epoch, size_t capacity, size_t* sizeOut, size_t* lineNumber) {
 char line[128];
 size_t gps_size = 0;
 while (fgets(line, sizeof(line), gps_route)) {
  ++*lineNumber;
  const size_t size = strcspn(line, "\r\n");
  if (!size && (line[0] == '\n' || !strcmp(line, "\r\n"))) {
   if (gps_size) break;
   continue;
  }
  const char* ending = line + size;
  if ((*ending ? strcmp(ending, "\n") && strcmp(ending, "\r\n") : !feof(gps_route)) ||
      !frondGpsSentence(line, size) || size + 2 > capacity - gps_size) {
   return false;
  }
  memcpy(gps_epoch + gps_size, line, size);
  memcpy(gps_epoch + gps_size + size, "\r\n", 2);
  gps_size += size + 2;
 }
 if (ferror(gps_route)) {
  return false;
 }
 *sizeOut = gps_size;
 return true;
}
