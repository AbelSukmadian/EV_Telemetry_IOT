"""Launcher lokal Windows/Linux untuk EV Telemetry Backend (Supabase + EMQX)."""
import asyncio
import sys
import uvicorn

if __name__ == "__main__":
    cfg = uvicorn.Config("main:app", host="0.0.0.0", port=8000)
    server = uvicorn.Server(cfg)
    if sys.platform == "win32":
        # Wajib SelectorEventLoop di Windows agar aiomqtt (add_reader/add_writer) berjalan mulus
        asyncio.run(server.serve(), loop_factory=asyncio.SelectorEventLoop)
    else:
        asyncio.run(server.serve())
