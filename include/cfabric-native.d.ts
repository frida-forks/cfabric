declare module "cfabric:native" {
    export interface NativeModule {}

    export type Int32 = number;

    export const NativeModuleRegistry: {
        getEnforcing<T extends NativeModule>(symbolPrefix: string): T;
    };
}
