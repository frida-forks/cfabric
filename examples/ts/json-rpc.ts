function respond(text: string): string {
    const request = JSON.parse(text);
    const id = request.id;
    if (request.method === "sum") {
        const left: number = request.params[0];
        const right: number = request.params[1];
        return JSON.stringify({jsonrpc: "2.0", id, result: left + right});
    }

    return JSON.stringify({
        jsonrpc: "2.0",
        id,
        error: {code: -32601, message: "Method not found"},
    });
}

console.log(respond('{"jsonrpc":"2.0","id":1,"method":"sum","params":[17,25]}'));
console.log(respond('{"jsonrpc":"2.0","id":2,"method":"unknown"}'));
