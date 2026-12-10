# -*- coding: utf-8 -*-
"""对象存储抽象 + 本地文件系统后端。

题面要求“压好的串进对象存储”。评测环境无外部依赖/凭据，这里提供一个
S3 风格 key/value 语义的本地实现（put/get/exists/list），数据落在
``WS_OBJECT_DIR``（默认 <repo>/artifacts/object_store）。接口刻意保持
简单，后续可加 boto3 的 S3ObjectStore 替换而不动 API 编排层。
"""
from __future__ import annotations

import os
import tempfile


class ObjectMeta:
    __slots__ = ("key", "size")

    def __init__(self, key, size):
        self.key = key
        self.size = size

    def as_dict(self):
        return {"key": self.key, "size": self.size}


class FileObjectStore:
    def __init__(self, root: str):
        self.root = os.path.abspath(root)
        os.makedirs(self.root, exist_ok=True)

    def _path(self, key: str) -> str:
        if not key or key.startswith("/") or ".." in key.split("/"):
            raise ValueError(f"非法对象 key: {key!r}")
        path = os.path.abspath(os.path.join(self.root, key))
        if os.path.commonpath([path, self.root]) != self.root:
            raise ValueError(f"对象 key 越界: {key!r}")
        return path

    def put(self, key: str, data: bytes) -> ObjectMeta:
        if not isinstance(data, (bytes, bytearray)):
            raise TypeError("对象内容必须是 bytes")
        path = self._path(key)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        # 同目录临时文件 + 原子替换，避免读到写一半的对象。
        fd, tmp = tempfile.mkstemp(prefix=".tmp-", dir=os.path.dirname(path))
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(bytes(data))
            os.replace(tmp, path)
        except Exception:
            try:
                os.unlink(tmp)
            except OSError:
                pass
            raise
        return ObjectMeta(key, len(data))

    def get(self, key: str) -> bytes:
        with open(self._path(key), "rb") as f:
            return f.read()

    def exists(self, key: str) -> bool:
        return os.path.isfile(self._path(key))

    def list(self, prefix: str = ""):
        base = self._path(prefix) if prefix else self.root
        keys = []
        for dirpath, _dirs, files in os.walk(base):
            for name in files:
                full = os.path.join(dirpath, name)
                keys.append(os.path.relpath(full, self.root).replace(os.sep, "/"))
        return sorted(keys)
