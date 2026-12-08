function normalizeConfig(text: string): string {
    const config = JSON.parse(text);
    const firstPort: number = config.ports[0];
    const portCount: number = config.ports.length;
    return JSON.stringify({
        service: config.service,
        firstPort,
        portCount,
        tls: config["tls-enabled"],
    });
}

console.log(normalizeConfig('{"service":"api","ports":[443,8443],"tls-enabled":true}'));
