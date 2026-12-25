#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "Assets.h"

namespace pocket {
uint16_t nextGlyph(const char* s, size_t& at, size_t end) {
  uint8_t c = s[at++];
  if (c<128) return c;
  if (c<0xc2 || c>=0xf5) return '?';
  int extra = c<0xe0 ? 1 : c<0xf0 ? 2 : 3;
  uint32_t value = c & (0x7f >> (extra+1));
  while (extra--) {
    if (at>=end || (s[at]&0xc0)!=0x80) return '?';
    value = (value<<6) | (s[at++]&0x3f);
  }
  return value>0xffff ? '?' : uint16_t(value);
}

const Glyph& lookup(const Font& font, uint16_t code) {
  if (code>=32 && code<=126) return font.glyphs[code-32];
  int first=95, last=font.count;
  while (first<last) {
    int mid=(first+last)/2;
    if (font.glyphs[mid].code < code) first=mid+1;
    else last=mid;
  }
  if (first<font.count && font.glyphs[first].code==code) return font.glyphs[first];
  return font.glyphs['?'-32];
}

int measure(const Font& font, const char* text) {
  size_t i=0, end=strlen(text);
  int w=0;
  while (i<end) w += lookup(font,nextGlyph(text,i,end)).width;
  return w;
}

constexpr int perPage = 6;
constexpr int maxLines = 256;
struct Line { uint16_t begin, end; };
struct Layout {
  Line lines[maxLines];
  int count = 0;
  int page = 0;
  int pages() const { return (count+perPage-1)/perPage; }
  void clear() { page=0; count=0; }

  void wrap(const char *s,size_t size) {
    count = 0;
    size_t i = 0;
    while (i<size && count<maxLines) {
      while (i<size && uint8_t(s[i])<=32) ++i;
      if (i>=size) break;
      size_t start=i, end=i, space=start;
      int width=0;
      while (i<size) {
        size_t prior=i;
        uint16_t ch=nextGlyph(s,i,size);
        if (ch=='\n' || ch=='\r') break;
        if (ch<=32) space=prior;
        width += lookup(body,ch).width;
        if (width>296) {
          end = space>start ? space : prior;
          i=end;
          break;
        }
        end=i;
      }
      if (end>start) lines[count++]={uint16_t(start),uint16_t(end)};
    }
    if (!count) page=0;
    else if (page>=pages()) page=pages()-1;
  }
};
} // namespace pocket
