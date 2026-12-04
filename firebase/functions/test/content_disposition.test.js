'use strict';
const test = require('node:test');
const assert = require('node:assert');
const { audioContentDisposition, asciiName, utf8Name } = require('../content_disposition');

test('plain English label', () => {
  assert.strictEqual(audioContentDisposition('Bilbi Jim&Buck'),
    `attachment; filename="Bilbi Jim&Buck.mp3"; filename*=UTF-8''Bilbi%20Jim%26Buck.mp3`);
});

test('Hebrew label keeps its UTF-8 name, ASCII falls back to "tale"', () => {
  const cd = audioContentDisposition('שלום עולם');
  assert.match(cd, /^attachment; filename="tale\.mp3"; filename\*=UTF-8''/);
  const enc = cd.split("UTF-8''")[1];
  assert.strictEqual(decodeURIComponent(enc), 'שלום עולם.mp3');
});

test('mixed label keeps the ASCII part', () => {
  assert.strictEqual(asciiName('Story #3 סיפור'), 'Story #3');
  assert.strictEqual(asciiName('Café'), 'Cafe');
});

test('unsafe characters cannot break the header or the path', () => {
  const cd = audioContentDisposition('a"b\\c/d:e*f?g<h>i|j\r\nk;l%m');
  assert.ok(!/[\r\n]/.test(cd));
  const ascii = cd.match(/filename="([^"]*)"/)[1];
  assert.strictEqual(ascii, 'a b c d e f g h i j k l m.mp3');
  assert.ok(!/['()*]/.test(cd.split("UTF-8''")[1]));
});

test('empty / dots-only / long labels', () => {
  assert.strictEqual(utf8Name(''), 'tale');
  assert.strictEqual(utf8Name('...'), 'tale');
  assert.ok(utf8Name('x'.repeat(200)).length <= 80);
});
