declare module "*/faultline.mjs" {
  type Arg = "number" | "string";
  interface Faultline {
    ccall(name: string, returns: "string", types: Arg[], args: unknown[]): string;
    ccall(name: string, returns: "number" | null, types: Arg[], args: unknown[]): number;
  }
  export default function load(): Promise<Faultline>;
}
