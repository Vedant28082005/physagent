"""
WebSocket MCP client — thin async wrapper around the ESP32 JSON-RPC server.
"""
import asyncio
import json
import websockets

class MCPClient:
    def __init__(self, uri: str):
        self.uri = uri
        self._ws = None
        self._call_id = 0

    async def connect(self):
        self._ws = await websockets.connect(self.uri)
        # MCP handshake
        result = await self._rpc("initialize", {})
        return result.get("serverInfo", {})

    async def disconnect(self):
        if self._ws:
            await self._ws.close()
            self._ws = None

    async def _rpc(self, method: str, params: dict) -> dict:
        self._call_id += 1
        msg = {"jsonrpc": "2.0", "id": self._call_id,
               "method": method, "params": params}
        await self._ws.send(json.dumps(msg))
        raw = await self._ws.recv()
        resp = json.loads(raw)
        if "error" in resp:
            raise RuntimeError(f"RPC error: {resp['error']}")
        return resp.get("result", {})

    async def call_tool(self, name: str, arguments: dict) -> dict:
        return await self._rpc("tools/call",
                               {"name": name, "arguments": arguments})

    async def list_tools(self) -> list:
        result = await self._rpc("tools/list", {})
        return result.get("tools", [])

    async def get_manifest(self) -> dict:
        return await self.call_tool("manifest_get", {})
